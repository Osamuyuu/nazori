// Engine-only command line front end (no JUCE, no plug-in): the Engine API (core/Engine.h) on WAV files, for the
// shell tests (tests/check_shell.py), the engine parity test (tools/parity/check_engine.py) and by hand.
//
// usage:
//   NazoriCli ref.wav tgt.wav out.wav [options]           correct () end to end (the form check_shell.py uses)
//   NazoriCli correct ref.wav tgt.wav out.wav [options]   the same
//   NazoriCli analyse in.wav out.nzd [--threads N] [--archive] [--reuse FILE] [--engine stub]
//                                                         analyse () and dump the Analysis (F0 track, marks, fractional
//                                                         marks, features; with --analyse-context also the analysis of
//                                                         the whole stretch, prefix wide_); --archive: also serialise (),
//                                                         deserialise () and analyse () with the restored analysis
//                                                         (AnalyseOptions::reuse), dumped with the prefixes ar_ / re_;
//                                                         --reuse: an archive (serialise ()'s bytes) to deserialise and
//                                                         give to analyse () (dumped: reuse_status, from_archive)
//   NazoriCli align ref.wav tgt.wav out.nzd [--offset S] [--method elastic|soens] [--flex narrow|normal|wide]
//                   [--protect on|off] [--threads N] [--analyses]
//                                                         analyse () both, align (), dump the Alignment (and with
//                                                         --analyses both analyses, prefixes ref_ / tgt_)
//   NazoriCli curves ref.wav tgt.wav out.nzd|out.csv [options] [--step S]
//                                                         correct () and dump its Curves
//   NazoriCli cache ref.wav tgt.wav [--threads N]         correct () with one EngineCache: fresh, a parameter change
//                                                         (timing 0.5), flexibility wide, another offset, a list of
//                                                         reference events, the same list, another one, no list again;
//                                                         prints what was reused and the times
//   NazoriCli cancel ref.wav [tgt.wav] --at-ms T1,T2,... [--threads N] [--stage analyse|align|correct]
//                                                         cancels analyse () of ref (or align () / correct () of the
//                                                         pair) through Progress T ms after the call started; prints
//                                                         the latency
//   NazoriCli gaps ref.wav tgt.wav [options]              correct () with a Progress that times the gaps between its
//                                                         isCancelled () calls; prints the largest ones and where
//   NazoriCli invalid                                     invalid arguments through every entry point and corrupt
//                                                         archives; prints a table, exit 0 when every one is refused
//   NazoriCli states                                      refineTakeState (pipeline.correct's 'too short' / 'mid mix
//                                                         silent') on synthetic takes; exit 0 when every case is right
//   NazoriCli overlap                                     two edited events of the reference over each other
//                                                         (makeReferenceMoves): the later one alone is followed
//   NazoriCli ceiling                                     the level match on a quiet take against a loud reference, transposed
//                                                         too: never above -1 dBFS, never below the take without it, the same
//                                                         in a full render, an edit's patches and those of Job::published
//   NazoriCli folds                                       takes sung lower than the pitch tracker looks (it finds them an
//                                                         octave up, the renderer's check puts them right): the curves are
//                                                         drawn where the plan, the notes and the sound are
//   NazoriCli numbers                                     doubles from and to text (core/dsp/NumberText), the way of
//                                                         this system's library against the one without <charconv>
//   NazoriCli restore ref.wav tgt.wav [--threads N] [--offset S] [options]
//                                                         what reopening a song costs with archived analyses: analyse,
//                                                         serialise, deserialise, complete (features), align the
//                                                         restored ones; correct () with them before and after the
//                                                         song was reopened (the same alignment, plan and audio); the
//                                                         size a stored tau map would add
//   NazoriCli edit ref.wav tgt.wav edits.json out.wav [options] [--region-out F] [--published-out F] [--dump F]
//                  [--report F] [--refs F] [--refs-out F] [--no-frozen-refs] [--repeat N]
//                                                         an edit as the plug-in makes it (docs/engine.md 15.7):
//                                                         correct () without edits (the published render, keepLayers),
//                                                         correct () with the edits and those references frozen
//                                                         (out.wav; --no-frozen-refs: the oracle-parity switch),
//                                                         renderRegion with its patches spliced (--region-out); the
//                                                         edit report (--report, JSON); the engine's inputs and
//                                                         results for the module path (--dump)
//   NazoriCli notes ref.wav tgt.wav [options] [--edits F] [--rooms all|I,J] [--brute] [--dump F]
//                  [--key] [--attack all|I,J] [--macro SPEC [--macro-out F]] [--handle I,T,U [--handle-out F]]
//                                                         describeNotes / noteFreeRoom; --brute checks every room limit
//                                                         by composing probes until the anchor clamps or something
//                                                         held gives way; (P2) --key: the
//                                                         reference's key suggestion (suggestKey, KEY lines: the top
//                                                         3); --attack: attackRange; --macro: correctPitch (SPEC =
//                                                         key=value pairs separated by ',': centre, drift, target
//                                                         semitone|scale|ghost, mask (12-bit, decimal), tuning,
//                                                         transition, include_edited 0|1, select all|I:J:K); --handle:
//                                                         addTimeHandle on note I at take time T, output time U (nan:
//                                                         where T plays); the new edits as JSON to --macro-out /
//                                                         --handle-out
// options of correct / curves:
//   --offset S          reference time (s) that coincides with target time 0 (default 0)
//   --timing X          박자 강도 0..1           --pitch X       음정 강도 0..1
//   --detail X          디테일 0..1              --octave auto|keep
//   --transpose N       -12..12 semitones        --match all|unison
//   --max-shift MS      20..500                  --timing-tol MS 0..100
//   --pitch-tol C       0..50 cents              --flex narrow|normal|wide
//   --protect on|off    --method elastic|soens   --threads N
//   --fine-tune C       -100..100 cents on top (미세 조율)
//   --level X           레벨 맞춤 0..1 (default 1)
//   --ref-edits FILE    the reference track edited by hand (TakeEdits JSON in the time of ref.wav): corrected alone as the
//                       plug-in does (Job::noReference), the target then follows it (Job::referenceMoves); --ref-out F: its
//                       audio
//   --keep A B          keep range in target samples (input outside is muted before the render)
//   --curves FILE       write the editor curves as CSV (t,reference,target,corrected,displacement,confidence,applied)
//   --cancel-after N    cancel through the progress interface after N progress reports (tests cancellation)
//   --engine real|stub  the real engine (default) or the stub (core/EngineStub.cpp)
//   --render-identity on|off   Job::renderIdentity (off: an identity plan renders no audio and nothing is written)
//   --context-pre F --context-post F   Job::context: the source audio before / after the target (WAV, the target's
//                       rate and channels; pipeline.correct's tgt_context_pre / post)
//   --analyse-context   the target is analysed with that audio (Job::analyseContext, AnalyseOptions::context; every
//                       command that analyses a target, analyse: in.wav)
//   --extent T0:T1[,T0:T1...]   Job::referenceExtent (seconds of target time; default empty = the reference is one
//                       event); --ref-events is another name for it
//   --hold-head  --hold-tail  --hold-edges (both)   Job::holdHead / holdTail
//   --archived          both analyses in their archived form, as the plug-in uses them (analyse, serialise,
//                       deserialise, complete): the plug-in's job on the same takes then gives the same output
//   --memory-limit-mb M Job::memory: a budget that refuses any request above M MB (status memoryLimit)
//   --edits FILE        Job::edits: TakeEdits JSON in take time (edit::fromJson, "nazori-take-edits")
//   --refs FILE         Job::refs: an NZRR blob (RenderRefs::serialise); --refs-out FILE writes JobResult::refs
//   --keep-layers       Job::keepLayers     --no-reference   Job::noReference (ref.wav is then not read: any path)
//   --harmony M         Job::harmony: off (default) / auto / on; the lines KEYS, HARMONY and HNOTE say what was found
//   --prior X           HarmonyJob::prior   --keys "t:scale[m],..."   HarmonyJob::keys (scale 0..11, m = minor; default: found)
//   (RESULT gains refs_valid, refs_frozen, refs_hash, edits_hash; an EDIT line reports notes, ghosts, bound, orphans,
//   clamped, layers, gain, ms_notes)
// Prints one line "RESULT key=value ..." (correct, cache, cancel, invalid) and exits 0 when everything was ok;
// correct / curves also report the process's peak private memory (peak_mb, Windows) and that before the call (base_mb).
#include "../core/Engine.h"
#include "../core/dsp/Numeric.h"
#include "../core/dsp/NumberText.h"
#include "../core/edit/EditCodec.h"
#include "../core/edit/Compose.h"
#include "../core/engine/AnalysisData.h"
#include "../core/io/ArrayDump.h"
#include "WavFile.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

#ifdef _WIN32
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <psapi.h>
 #pragma comment (lib, "psapi.lib")
#endif

using namespace nazori;

namespace
{
    /** The process's private memory now and at its peak (MB; Windows: PrivateUsage / PeakPagefileUsage), -1 elsewhere. */
    void privateMemoryMb (double& now, double& peak)
    {
        now = peak = -1.0;
       #ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX pmc {};
        if (GetProcessMemoryInfo (GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*> (&pmc), sizeof (pmc)))
        {
            now = (double) pmc.PrivateUsage / 1048576.0;
            peak = (double) pmc.PeakPagefileUsage / 1048576.0;
        }
       #endif
    }

    using Clock = std::chrono::steady_clock;
    double msSince (Clock::time_point t0) { return std::chrono::duration<double, std::milli> (Clock::now() - t0).count(); }

    struct CountingProgress final : Progress
    {
        CountingProgress() : start (Clock::now()) {}
        void report (Stage s, double f) noexcept override
        {
            ++reports;
            if ((int) s < (int) lastStage || ((int) s == (int) lastStage && f + 1e-12 < lastFraction))
                ++nonMonotonic;
            if ((int) s != (int) lastStage)
                ++stagesSeen;
            lastStage = s;
            lastFraction = f;
        }
        bool isCancelled() const noexcept override
        {
            if (cancelAfter >= 0 && reports >= cancelAfter)
                return true;
            if (cancelAtMs >= 0.0 && msSince (start) >= cancelAtMs)
                return true;
            return false;
        }

        Clock::time_point start;
        long reports = 0, cancelAfter = -1, nonMonotonic = 0, stagesSeen = 0;
        double cancelAtMs = -1.0;
        Stage lastStage = Stage::analyse;
        double lastFraction = 0.0;
    };

    std::vector<const float*> pointers (const wav::Audio& a)
    {
        std::vector<const float*> p;
        for (const auto& c : a.channels)
            p.push_back (c.data());
        return p;
    }

    Take takeOf (const wav::Audio& a, const std::vector<const float*>& p)
    {
        return { p.data(), (int) p.size(), a.numSamples(), a.sampleRate };
    }

    struct Args
    {
        std::vector<std::string> positional;
        Job job;
        std::string curvesPath, engine = "real", stage = "analyse", atMs, contextPre, contextPost, reusePath;
        long cancelAfter = -1;
        bool archive = false, analyses = false, archived = false;
        double curveStep = 0.01, memoryLimitMb = -1.0;
        AlignOptions alignOptions;
        bool ok = true;
        // the note editor (correct / edit)
        std::string editsPath, refsPath, refsOutPath, regionOut, publishedOut, dumpPath, reportPath, rooms;
        std::string refMovesPath, refEditsPath, refOutPath;
        bool noFrozenRefs = false, brute = false;
        std::shared_ptr<harmony::KeyMap> keys;                  // --keys, --key-tuning, --key-evidence
        double keyTuning = 0.0, keyEvidence = 0.0;
        int repeat = 1;
        // (P2) notes: the key suggestion, attack ranges, the 음정 맞춤 macro, a time handle
        bool key = false;
        std::string attack, macro, macroOut, handle, handleOut;
    };

    /** Job::memory for --memory-limit-mb: refuses any request above the limit, records the largest request. */
    struct LimitBudget final : MemoryBudget
    {
        explicit LimitBudget (int64_t limitIn) : limit (limitIn) {}
        bool acquire (Stage, int64_t bytes) noexcept override
        {
            largest = std::max (largest, bytes);
            ++requests;
            return bytes <= limit;
        }
        void release() noexcept override {}
        int64_t limit = 0, largest = 0;
        int requests = 0;
    };

    Args parse (int argc, char* argv[], int first)
    {
        Args a;
        for (int i = first; i < argc; ++i)
        {
            const std::string s = argv[i];
            const bool hasValue = i + 1 < argc;
            auto num = [&] { return std::atof (argv[++i]); };
            auto str = [&] { return std::string (argv[++i]); };
            Params& p = a.job.params;
            if (s.rfind ("--", 0) != 0)                 a.positional.push_back (s);
            else if (s == "--offset" && hasValue)       a.job.offsetSeconds = num();
            else if (s == "--timing" && hasValue)       p.timingAmount = num();
            else if (s == "--pitch" && hasValue)        p.pitchAmount = num();
            else if (s == "--detail" && hasValue)       p.detail = num();
            else if (s == "--octave" && hasValue)       p.octave = str() == "keep" ? OctaveMode::keep : OctaveMode::automatic;
            else if (s == "--transpose" && hasValue)    p.transpose = std::atoi (argv[++i]);
            else if (s == "--match" && hasValue)        p.matchMode = str() == "unison" ? MatchMode::unisonOnly : MatchMode::all;
            else if (s == "--max-shift" && hasValue)    p.maxShiftMs = num();
            else if (s == "--timing-tol" && hasValue)   p.timingTolMs = num();
            else if (s == "--pitch-tol" && hasValue)    p.pitchTolCents = num();
            else if (s == "--flex" && hasValue)
            {
                const std::string v = str();
                p.flexibility = v == "narrow" ? Flexibility::narrow : v == "wide" ? Flexibility::wide : Flexibility::normal;
            }
            else if (s == "--protect" && hasValue)      p.protect = str() != "off";
            else if (s == "--fine-tune" && hasValue)    p.fineCents = num();
            else if (s == "--level" && hasValue)        p.levelAmount = num();
            else if (s == "--ref-edits" && hasValue)    a.refEditsPath = str();
            else if (s == "--ref-out" && hasValue)      a.refOutPath = str();
            else if (s == "--ref-moves" && hasValue)    a.refMovesPath = str();
            else if (s == "--method" && hasValue)       a.job.method = str() == "soens" ? AlignMethod::soens : AlignMethod::elastic;
            else if (s == "--threads" && hasValue)      a.job.numThreads = std::atoi (argv[++i]);
            else if (s == "--keep" && i + 2 < argc)     { a.job.keepStart = std::atoll (argv[++i]); a.job.keepEnd = std::atoll (argv[++i]); }
            else if (s == "--curves" && hasValue)       a.curvesPath = str();
            else if (s == "--cancel-after" && hasValue) a.cancelAfter = std::atol (argv[++i]);
            else if (s == "--engine" && hasValue)       a.engine = str();
            else if (s == "--stage" && hasValue)        a.stage = str();
            else if (s == "--at-ms" && hasValue)        a.atMs = str();
            else if (s == "--step" && hasValue)         a.curveStep = num();
            else if (s == "--archive")                  a.archive = true;
            else if (s == "--analyses")                 a.analyses = true;
            else if (s == "--archived")                 a.archived = true;
            else if (s == "--render-identity" && hasValue) a.job.renderIdentity = str() != "off";
            else if (s == "--context-pre" && hasValue)  a.contextPre = str();
            else if (s == "--context-post" && hasValue) a.contextPost = str();
            else if (s == "--analyse-context")          a.job.analyseContext = true;
            else if (s == "--hold-head")                a.job.holdHead = true;
            else if (s == "--hold-tail")                a.job.holdTail = true;
            else if (s == "--hold-edges")               a.job.holdHead = a.job.holdTail = true;
            else if (s == "--reuse" && hasValue)        a.reusePath = str();
            else if (s == "--memory-limit-mb" && hasValue) a.memoryLimitMb = num();
            else if (s == "--edits" && hasValue)        a.editsPath = str();
            else if (s == "--refs" && hasValue)         a.refsPath = str();
            else if (s == "--refs-out" && hasValue)     a.refsOutPath = str();
            else if (s == "--keep-layers")              a.job.keepLayers = true;
            else if (s == "--no-reference")             a.job.noReference = true;
            else if (s == "--harmony" && hasValue)
            {
                const std::string v = str();
                a.job.harmony.mode = v == "on" ? harmony::Mode::on : v == "auto" ? harmony::Mode::automatic : harmony::Mode::off;
            }
            else if (s == "--prior" && hasValue)        a.job.harmony.prior = num();
            else if (s == "--keys" && hasValue)
            {
                auto m = std::make_shared<harmony::KeyMap>();
                std::string list = str();
                for (size_t at = 0; at < list.size();)
                {
                    const size_t end = std::min (list.size(), list.find (',', at));
                    const std::string one = list.substr (at, end - at);
                    harmony::KeySpan k;
                    double t = 0.0;
                    if (std::sscanf (one.c_str(), "%lf:%d", &t, &k.scale) == 2)
                    {
                        // T:SCALE[m][/OTHER/MARGIN]
                        const size_t rest = one.find ('/');
                        k.minor = one.substr (0, rest).back() == 'm';
                        k.margin = 1.0e9;
                        if (rest != std::string::npos)
                            std::sscanf (one.c_str() + rest, "/%d/%lf", &k.other, &k.margin);
                        k.t0 = m->spans.empty() ? -std::numeric_limits<double>::infinity() : t;
                        k.t1 = std::numeric_limits<double>::infinity();
                        if (! m->spans.empty())
                            m->spans.back().t1 = t;
                        m->spans.push_back (k);
                    }
                    at = end + 1;
                }
                m->tuningCents = a.keyTuning;
                m->evidence = a.keyEvidence;
                a.keys = m;
                a.job.harmony.keys = m;
            }
            else if ((s == "--key-tuning" || s == "--key-evidence") && hasValue)
            {
                (s == "--key-tuning" ? a.keyTuning : a.keyEvidence) = num();
                if (a.keys != nullptr)
                {
                    a.keys->tuningCents = a.keyTuning;
                    a.keys->evidence = a.keyEvidence;
                }
            }
            else if (s == "--no-frozen-refs")           a.noFrozenRefs = true;
            else if (s == "--region-out" && hasValue)   a.regionOut = str();
            else if (s == "--published-out" && hasValue) a.publishedOut = str();
            else if (s == "--dump" && hasValue)         a.dumpPath = str();
            else if (s == "--report" && hasValue)       a.reportPath = str();
            else if (s == "--repeat" && hasValue)       a.repeat = std::max (1, std::atoi (argv[++i]));
            else if (s == "--rooms" && hasValue)        a.rooms = str();
            else if (s == "--brute")                    a.brute = true;
            else if (s == "--key")                      a.key = true;
            else if (s == "--attack" && hasValue)       a.attack = str();
            else if (s == "--macro" && hasValue)        a.macro = str();
            else if (s == "--macro-out" && hasValue)    a.macroOut = str();
            else if (s == "--handle" && hasValue)       a.handle = str();
            else if (s == "--handle-out" && hasValue)   a.handleOut = str();
            else if ((s == "--extent" || s == "--ref-events") && hasValue)
            {
                // T0:T1,T0:T1,...
                const std::string v = str();
                size_t pos = 0;
                while (pos < v.size())
                {
                    const size_t comma = v.find (',', pos);
                    const std::string part = v.substr (pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    const size_t colon = part.find (':');
                    if (colon == std::string::npos)
                    {
                        std::printf ("bad --extent span %s\n", part.c_str());
                        a.ok = false;
                        break;
                    }
                    a.job.referenceExtent.spans.push_back ({ std::strtod (part.substr (0, colon).c_str(), nullptr),
                                                              std::strtod (part.substr (colon + 1).c_str(), nullptr) });
                    pos = comma == std::string::npos ? v.size() : comma + 1;
                }
            }
            else
            {
                std::printf ("unknown option %s\n", s.c_str());
                a.ok = false;
            }
        }
        a.alignOptions = AlignOptions::fromParams (a.job.params, a.job.method);
        a.job.curveStep = a.curveStep;
        return a;
    }

    const EngineImpl& engineFor (const Args& a) { return a.engine == "stub" ? stubEngine() : realEngine(); }

    bool readWav (const std::string& path, wav::Audio& out)
    {
        std::string err;
        if (! wav::read (path, out, err))
        {
            std::printf ("RESULT status=io error=%s\n", err.c_str());
            return false;
        }
        return true;
    }

    bool readFileBytes (const std::string& path, std::string& out)
    {
        out.clear();
        FILE* f = std::fopen (path.c_str(), "rb");
        if (f == nullptr)
            return false;
        char buf[65536];
        size_t n = 0;
        while ((n = std::fread (buf, 1, sizeof (buf), f)) > 0)
            out.append (buf, n);
        const bool ok = std::ferror (f) == 0;
        std::fclose (f);
        return ok;
    }

    bool writeFileBytes (const std::string& path, const void* data, size_t size)
    {
        FILE* f = std::fopen (path.c_str(), "wb");
        if (f == nullptr)
            return false;
        const bool ok = size == 0 || std::fwrite (data, 1, size, f) == size;
        return std::fclose (f) == 0 && ok;
    }

    /** --context-pre / --context-post: the source audio around the target. */
    struct ContextAudio
    {
        wav::Audio pre, post;
        std::vector<const float*> prePtrs, postPtrs;

        bool read (const Args& a)
        {
            if ((! a.contextPre.empty() && ! readWav (a.contextPre, pre)) || (! a.contextPost.empty() && ! readWav (a.contextPost, post)))
                return false;
            prePtrs = pointers (pre);
            postPtrs = pointers (post);
            return true;
        }
        RenderContext context() const
        {
            RenderContext c;
            if (! prePtrs.empty())
                c.pre = takeOf (pre, prePtrs);
            if (! postPtrs.empty())
                c.post = takeOf (post, postPtrs);
            return c;
        }
    };

    /** What the target of a job is analysed with (Job::analyseContext). */
    AnalyseOptions targetOptions (const Job& job)
    {
        AnalyseOptions o;
        o.numThreads = job.numThreads;
        o.context = job.analyseContext ? &job.context : nullptr;
        return o;
    }

    /** --edits FILE: the TakeEdits JSON ("nazori-take-edits", take time: edit::fromJson). */
    bool readEdits (const std::string& path, TakeEdits& out)
    {
        std::string text, err;
        if (! readFileBytes (path, text) || ! edit::fromJson (text, out, &err))
        {
            std::printf ("RESULT status=io error=edits:%s\n", err.empty() ? "unreadable" : err.c_str());
            return false;
        }
        return true;
    }

    /** --ref-moves FILE: Job::referenceMoves as the plug-in's job dump writes them (float64: step, n, move, cents, m, gain). */
    bool readRefMoves (const std::string& path, std::shared_ptr<const ReferenceMoves>& out)
    {
        std::string bytes;
        auto m = std::make_shared<ReferenceMoves>();
        if (readFileBytes (path, bytes) && bytes.size() >= 3 * sizeof (double) && bytes.size() % sizeof (double) == 0)
        {
            std::vector<double> v (bytes.size() / sizeof (double));
            std::memcpy (v.data(), bytes.data(), bytes.size());
            const auto n = (size_t) v[1];
            if (v.size() >= 3 + 2 * n && v.size() == 3 + 2 * n + (size_t) v[2 + 2 * n])
            {
                const auto at = [&v] (size_t k) { return v.begin() + (std::ptrdiff_t) k; };
                m->step = v[0];
                m->move.assign (at (2), at (2 + n));
                m->cents.assign (at (2 + n), at (2 + 2 * n));
                m->gain.assign (at (3 + 2 * n), v.end());
                out = std::move (m);
                return true;
            }
        }
        std::printf ("RESULT status=io error=ref-moves\n");
        return false;
    }

    /** --refs FILE: an NZRR blob (RenderRefs::serialise). */
    bool readRefs (const std::string& path, RenderRefs& out)
    {
        std::string bytes;
        if (! readFileBytes (path, bytes)
            || RenderRefs::deserialise ((const uint8_t*) bytes.data(), bytes.size(), out) != Status::ok)
        {
            std::printf ("RESULT status=io error=refs\n");
            return false;
        }
        return true;
    }

    bool writeRefs (const std::string& path, const RenderRefs& refs)
    {
        const std::vector<uint8_t> b = refs.serialise();
        if (! writeFileBytes (path, b.data(), b.size()))
        {
            std::printf ("RESULT status=io error=refs-out\n");
            return false;
        }
        return true;
    }

    std::string hex16 (uint64_t v)
    {
        char buf[24];
        std::snprintf (buf, sizeof (buf), "%016llx", (unsigned long long) v);
        return buf;
    }

    //==============================================================================
    void dumpAnalysis (io::ArrayDump& d, const std::string& p, const AnalysisData& a)
    {
        d.addScalarInt (p + "sr", a.sr);
        d.addScalar (p + "sample_rate", a.sampleRate);
        d.addScalarInt (p + "n_samples", a.numSamples);
        d.addScalarInt (p + "n_channels", a.numChannels);
        d.addScalar (p + "duration_s", a.durationS);
        d.addScalarInt (p + "content_hash", (int64_t) a.contentHash);
        d.addScalarInt (p + "from_archive", a.fromArchive ? 1 : 0);
        d.addScalar (p + "f0_hop_s", a.f0.hopS);
        d.add (p + "f0_cents", a.f0.f0Cents);
        d.add (p + "voicing_prob", a.f0.voicingProb);
        d.add (p + "periodicity", a.f0.periodicity);
        d.add (p + "marks", a.marks);
        d.add (p + "marks_frac", a.marksFrac);
        if (a.hasFeatures)
        {
            const auto& f = a.features;
            const auto n = (int64_t) f.n;
            d.addScalar (p + "feat_hop_s", f.hopS);
            d.addF64 (p + "envelope", f.envelope.data(), { n, (int64_t) (n > 0 ? f.envelope.size() / (size_t) n : 0) });
            d.addF64 (p + "onset", f.onset.data(), { n, (int64_t) (n > 0 ? f.onset.size() / (size_t) n : 0) });
            d.add (p + "energy", f.energy);
            d.addBool (p + "voiced", f.voiced);
            d.add (p + "semitones", f.semitones);
            d.add (p + "slope", f.slope);
            d.add (p + "classes", f.classes);
            d.addScalar (p + "floor", f.floor);
        }
        if (a.wide != nullptr)
        {
            d.addScalarInt (p + "n_pre", a.wideStart);
            d.addScalarInt (p + "first", a.wideFirst);
            dumpAnalysis (d, p + "wide_", *a.wide);
        }
    }

    void dumpAlignment (io::ArrayDump& d, const Alignment& al)
    {
        d.addScalar ("step", al.step);
        d.add ("tau", al.tau);
        d.add ("confidence", al.confidence);
        d.addScalar ("octave_offset_cents", al.octaveOffsetCents);
        d.addScalar ("pitch_offset_cents", al.pitchOffsetCents);
        d.addScalar ("offset_s", al.offsetSeconds);
        d.addScalarInt ("has_rigid_cells", al.hasRigidCells ? 1 : 0);
        d.addBool ("rigid_cells", al.rigidCells);
        std::vector<double> t0, t1, c, s, disp;
        for (const auto& ph : al.phrases)
        {
            t0.push_back (ph.t0);
            t1.push_back (ph.t1);
            c.push_back (ph.confidence);
            s.push_back (ph.soundSeconds);
            disp.push_back (ph.displacement);
        }
        d.add ("ph_t0", t0);
        d.add ("ph_t1", t1);
        d.add ("ph_conf", c);
        d.add ("ph_sound_s", s);
        d.add ("ph_disp", disp);
        d.addString ("reason", al.reason);
        std::string w;
        for (const auto& x : al.warnings)
            w += (w.empty() ? "" : "\n") + x;
        d.addString ("warnings", w);
        d.addString ("method", toString (al.options.method));
        d.addScalarInt ("reference_silent", al.referenceSilent ? 1 : 0);
        d.addScalarInt ("target_silent", al.targetSilent ? 1 : 0);
        d.addScalar ("target_sound_below_floor", al.noise.targetSoundBelowFloor);
    }

    void dumpCurves (io::ArrayDump& d, const Curves& c)
    {
        d.addScalar ("curve_step", c.step);
        d.addScalar ("curve_start", c.start);
        d.add ("c_reference", c.reference);
        d.add ("c_target", c.target);
        d.add ("c_corrected", c.corrected);
        d.add ("c_displacement", c.displacement);
        d.add ("c_confidence", c.confidence);
        d.add ("c_applied", c.applied);
    }

    bool save (const io::ArrayDump& d, const std::string& path)
    {
        std::string err;
        if (! d.save (path, err))
        {
            std::printf ("RESULT status=io error=%s\n", err.c_str());
            return false;
        }
        return true;
    }

    //==============================================================================
    /** The analysis of a take in the form the plug-in uses (docs/engine.md 12): analyse, serialise, deserialise,
        complete (the features from the audio, the F0 track and marks from the archive). */
    Status archivedAnalysis (const EngineImpl& e, const Take& take, AnalyseOptions o, Analysis& out)
    {
        Analysis fresh;
        Status st = e.analyse (take, fresh, nullptr, o);
        if (st != Status::ok || fresh.contentHash() == 0)
        {
            out = fresh;
            return st;
        }
        const auto blob = fresh.serialise();
        Analysis restored;
        if ((st = Analysis::deserialise (blob.data(), blob.size(), restored)) != Status::ok)
            return st;
        o.reuse = &restored;
        return e.analyse (take, out, nullptr, o);
    }

    /** Both analyses of a job in their archived form (--archived); false after an error message. */
    bool archivedAnalyses (const EngineImpl& e, Job& job, Analysis& reference, Analysis& target)
    {
        AnalyseOptions refOptions;
        refOptions.numThreads = job.numThreads;
        if ((! job.noReference && archivedAnalysis (e, job.reference, refOptions, reference) != Status::ok)
            || archivedAnalysis (e, job.target, targetOptions (job), target) != Status::ok)
        {
            std::printf ("RESULT status=error what=archived_analyses\n");
            return false;
        }
        if (! job.noReference)
            job.referenceAnalysis = &reference;
        job.targetAnalysis = &target;
        return true;
    }

    /** pipeline.summary's time_shift_ms and pitch_shift_cents of a plan, and the alignment's mean confidence. */
    struct Sizes
    {
        double timeMedianMs = 0.0, timeMaxMs = 0.0, pitchMedianCents = 0.0, pitchMaxCents = 0.0, confidence = 0.0;
        size_t pitchPoints = 0;
    };
    Sizes sizesOf (const JobResult& r)
    {
        Sizes s;
        std::vector<double> d, v;
        for (size_t k = 0; k < r.plan.outTime.size(); ++k)
            d.push_back (std::abs (r.plan.outTime[k] - (double) k * r.plan.step) * 1e3);
        for (const double c : r.plan.shiftCents)
            if (c != 0.0)
                v.push_back (std::abs (c));
        s.pitchPoints = v.size();
        if (! d.empty())
        {
            s.timeMaxMs = *std::max_element (d.begin(), d.end());
            s.timeMedianMs = dsp::npMedian (d.data(), d.size());
        }
        if (! v.empty())
        {
            s.pitchMaxCents = *std::max_element (v.begin(), v.end());
            s.pitchMedianCents = dsp::npMedian (v.data(), v.size());
        }
        if (! r.alignment.confidence.empty())
            s.confidence = dsp::npMean (r.alignment.confidence.data(), r.alignment.confidence.size());
        return s;
    }

    int cmdCorrect (const Args& a)
    {
        if (a.positional.size() < 3)
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        // --no-reference: the target alone (Job::noReference); ref.wav is not read (any path)
        if ((! a.job.noReference && ! readWav (a.positional[0], ref)) || ! readWav (a.positional[1], tgt) || ! beside.read (a))
            return 2;
        const auto refPtrs = pointers (ref), tgtPtrs = pointers (tgt);
        Job job = a.job;
        if (! a.job.noReference)
            job.reference = takeOf (ref, refPtrs);
        job.target = takeOf (tgt, tgtPtrs);
        // the note editor: --edits FILE (TakeEdits JSON, take time), --refs FILE (an NZRR blob: Job::refs)
        if (! a.editsPath.empty() && ! readEdits (a.editsPath, job.edits))
            return 2;
        if (! a.refsPath.empty() && ! readRefs (a.refsPath, job.refs))
            return 2;
        if (! a.refMovesPath.empty() && ! readRefMoves (a.refMovesPath, job.referenceMoves))
            return 2;
        job.context = beside.context();
        CountingProgress progress;
        progress.cancelAfter = a.cancelAfter;
        const EngineImpl& e = engineFor (a);
        if (! a.refEditsPath.empty())
        {
            Job own;
            own.noReference = true;
            own.target = job.reference;
            own.params = a.job.params;
            JobResult edited;
            if (! readEdits (a.refEditsPath, own.edits) || e.correct (own, edited, nullptr) != Status::ok)
            {
                std::printf ("RESULT status=error what=ref-edits\n");
                return 2;
            }
            job.referenceMoves = makeReferenceMoves ({ { &edited.plan, 0.0 } }, job.reference.duration());
            if (! a.refOutPath.empty())
            {
                wav::Audio out;
                out.sampleRate = ref.sampleRate;
                out.channels = std::move (edited.audio);
                std::string err;
                if (! wav::writeFloat (a.refOutPath, out, err))
                    std::printf ("write error: %s\n", err.c_str());
            }
        }
        LimitBudget budget (a.memoryLimitMb >= 0.0 ? (int64_t) (a.memoryLimitMb * 1048576.0) : 0);
        if (a.memoryLimitMb >= 0.0)
            job.memory = &budget;

        // --archived: the analyses as the plug-in makes them (not timed with the call)
        Analysis refArchived, tgtArchived;
        if (a.archived && ! archivedAnalyses (e, job, refArchived, tgtArchived))
            return 4;

        JobResult result;
        double baseMb = 0.0, peakBefore = 0.0, nowMb = 0.0, peakMb = 0.0;
        privateMemoryMb (baseMb, peakBefore);
        const auto t0 = Clock::now();
        const Status st = e.correct (job, result, &progress);
        const double ms = msSince (t0);
        privateMemoryMb (nowMb, peakMb);

        bool wrote = false;
        const bool noAudio = st == Status::ok && result.audio.empty() && ! job.renderIdentity;
        if (st == Status::ok && ! noAudio)
        {
            wav::Audio out;
            out.sampleRate = tgt.sampleRate;
            out.channels = std::move (result.audio);
            std::string err;
            wrote = wav::writeFloat (a.positional[2], out, err);
            if (! wrote)
                std::printf ("write error: %s\n", err.c_str());
            if (! a.curvesPath.empty())
                if (FILE* f = std::fopen (a.curvesPath.c_str(), "w"))
                {
                    std::fprintf (f, "t,reference,target,corrected,displacement,confidence,applied,gain\n");
                    const auto& c = result.curves;
                    for (size_t k = 0; k < c.size(); ++k)
                    {
                        const auto& pl = result.plan;
                        const auto g = (size_t) std::floor ((c.start + (double) k * c.step) / pl.step + 0.5);
                        std::fprintf (f, "%.6f,%g,%g,%g,%g,%g,%g,%g\n", c.start + (double) k * c.step, c.reference[k],
                                      c.target[k], c.corrected[k], c.displacement[k], c.confidence[k],
                                      k < c.applied.size() ? c.applied[k] : 0.0f,
                                      g < pl.gainLin.size() ? pl.gainLin[g] : 1.0);
                    }
                    std::fclose (f);
                }
        }
        const double seconds = tgt.sampleRate > 0 ? (double) tgt.numSamples() / tgt.sampleRate : 0.0;
        size_t voicedRef = 0, voicedTgt = 0;
        for (size_t k = 0; k < result.curves.size(); ++k)
        {
            voicedRef += std::isfinite (result.curves.reference[k]) ? 1 : 0;
            voicedTgt += std::isfinite (result.curves.target[k]) ? 1 : 0;
        }
        if (st == Status::ok && ! a.refsOutPath.empty() && ! writeRefs (a.refsOutPath, result.refs))
            return 2;
        // the take-level state (the Python's string with '_' for ' '), the shares, the edges, the octave spans, the parts
        std::string state = toString (result.state);
        std::replace (state.begin(), state.end(), ' ', '_');
        const auto& m = result.ms;
        // what pipeline.summary reports besides the RESULT line's fields (the reference events and held edges too)
        const Sizes z = sizesOf (result);
        auto marksOf = [] (const Analysis& an) { return an.data != nullptr ? an.data->marks.size() : (size_t) 0; };
        // the target's analysis in one number: the checksum of its archive
        const auto targetBytes = result.targetAnalysis.serialise();
        std::printf ("SUMMARY method=%s time_shift_median_ms=%.17g time_shift_max_ms=%.17g pitch_points=%zu "
                     "pitch_shift_median_c=%.17g pitch_shift_max_c=%.17g confidence_mean=%.17g warnings=%zu "
                     "head_held_s=%.17g tail_held_s=%.17g marks_ref=%zu marks_tgt=%zu target_sound_below_floor=%.17g "
                     "reference_silent=%d reused_ref=%d reused_tgt=%d analysed_with_context=%d ref_events=%zu "
                     "analysis_tgt=%s\n",
                     toString (result.alignment.options.method), z.timeMedianMs, z.timeMaxMs, z.pitchPoints,
                     z.pitchMedianCents, z.pitchMaxCents, z.confidence, result.alignment.warnings.size(),
                     result.plan.headHeldSeconds, result.plan.tailHeldSeconds, marksOf (result.referenceAnalysis),
                     marksOf (result.targetAnalysis), result.alignment.noise.targetSoundBelowFloor,
                     result.alignment.referenceSilent ? 1 : 0, result.reused.referenceAnalysis ? 1 : 0,
                     result.reused.targetAnalysis ? 1 : 0,
                     result.targetAnalysis.data != nullptr && result.targetAnalysis.data->wide != nullptr ? 1 : 0,
                     job.referenceExtent.spans.size(),
                     hex16 (engine::archiveChecksum (targetBytes.data(), targetBytes.size())).c_str());
        if (const auto* h = result.plan.harmony.get())
        {
            std::printf ("KEYS tuning=%.2f evidence=%.1f", h->keys.tuningCents, h->keys.evidence);
            for (const auto& k : h->keys.spans)
                std::printf (" %.3f:%d%s:%d:%.1f", std::max (-1.0e6, k.t0), k.scale, k.minor ? "m" : "", k.other, k.margin);
            std::printf ("\nHARMONY harmony_s=%.3f double_s=%.3f main_steps=%d main_share=%.3f on_top=%.1f pitch_only=%d notes=%zu\n",
                         h->harmonySeconds, h->doubleSeconds, h->mainSteps, h->mainShare, h->onTopCents, result.plan.pitchOnly ? 1 : 0,
                         h->notes.size());
            for (const auto& x : h->notes)
                std::printf ("HNOTE %.4f %.4f %.2f %d %d %d %d %d %d %.2f %.2f %.2f %.2f %.3f\n", x.t0, x.t1, x.sung, x.harmony ? 1 : 0,
                             x.semitone == harmony::kNoSemitone ? -999 : x.semitone,
                             x.reference == harmony::kNoSemitone ? -999 : x.reference, x.steps, x.line ? 1 : 0, x.passing ? 1 : 0,
                             x.wanted, x.margin, x.listed, x.interval, x.seconds);
        }
        // the note editor's results
        std::printf ("EDIT notes=%zu ghosts=%zu bound=%d orphans=%zu clamped=%zu layers=%d gain=%d no_reference=%d "
                     "keep_layers=%d ms_notes=%.2f\n",
                     result.notes.notes.size(), result.referenceNotes.size(), result.editReport.bound,
                     result.editReport.orphans.size(), result.editReport.clampedAnchors.size(),
                     result.plan.layers != nullptr ? 1 : 0, result.plan.gainLin.empty() ? 0 : 1,
                     job.noReference ? 1 : 0, job.keepLayers ? 1 : 0, m.notes);
        std::printf ("RESULT status=%s engine=%s stub=%d ms=%.1f xrt=%.1f channels=%d samples=%lld rate=%.0f "
                     "plan_identity=%d curves=%zu curves_ref_voiced=%zu curves_tgt_voiced=%zu reason=%s K=%.0f "
                     "reports=%ld stages=%ld nonmonotonic=%ld written=%d audio=%d base_mb=%.1f peak_mb=%.1f "
                     "state=%s matched_share=%.17g covered_share=%.17g sound_s=%.17g edge_fade_s=%g head_gap_s=%.17g "
                     "head_lost_s=%.17g tail_gap_s=%.17g tail_lost_s=%.17g oct_ref=%zu oct_tgt=%zu "
                     "ms_analyse=%.1f ms_align=%.1f ms_octave=%.1f ms_plan=%.1f ms_edits=%.2f ms_render=%.1f ms_curves=%.1f "
                     "memory_needed=%lld memory_stage=%s memory_requests=%d memory_largest=%lld archived=%d "
                     "refs_valid=%d refs_frozen=%d refs_hash=%s edits_hash=%s\n",
                     toString (st), e.version(), e.isStub ? 1 : 0, ms, ms > 0 ? seconds * 1000.0 / ms : 0.0,
                     (int) tgt.channels.size(), (long long) tgt.numSamples(), tgt.sampleRate,
                     result.plan.isIdentity() ? 1 : 0, result.curves.size(), voicedRef, voicedTgt,
                     result.alignment.reason.empty() ? "-" : "prior", result.plan.referenceOffsetCents,
                     progress.reports, progress.stagesSeen, progress.nonMonotonic, wrote ? 1 : 0, noAudio ? 0 : 1,
                     baseMb, peakMb, state.c_str(), result.plan.matchedShare, result.plan.coveredShare,
                     result.plan.soundSeconds, result.plan.edgeFadeSeconds, result.plan.headGapSeconds,
                     result.plan.headLostSeconds, result.plan.tailGapSeconds, result.plan.tailLostSeconds,
                     result.referenceOctaveSpans.size(), result.targetOctaveSpans.size(), m.analyse, m.align,
                     m.octaveSpans, m.plan, m.edits, m.render, m.curves, (long long) result.memoryNeededBytes,
                     toString (result.memoryStage), budget.requests, (long long) budget.largest, a.archived ? 1 : 0,
                     result.refs.valid ? 1 : 0, result.refsFrozen ? 1 : 0, hex16 (result.refs.hash()).c_str(),
                     hex16 (job.edits.hash()).c_str());
        {
            double lo = 1.0, hi = 1.0;
            for (size_t k = 0; k < result.plan.gainLin.size(); ++k)
            {
                lo = k == 0 ? result.plan.gainLin[k] : std::min (lo, result.plan.gainLin[k]);
                hi = k == 0 ? result.plan.gainLin[k] : std::max (hi, result.plan.gainLin[k]);
            }
            std::string stretches;
            for (const auto& o : result.plan.octaveShifts)
                stretches += (stretches.empty() ? "" : ",") + std::to_string (o.t0) + ":" + std::to_string (o.t1) + ":"
                           + std::to_string ((int) o.cents);
            std::printf ("MATCH level_db=%.3f gain_min_db=%.3f gain_max_db=%.3f octave_below=%.4f octave_above=%.4f "
                         "octave_shifts=%s reference_moves=%d\n",
                         result.plan.levelDb, 20.0 * std::log10 (std::max (lo, 1e-9)), 20.0 * std::log10 (std::max (hi, 1e-9)),
                         result.plan.octaveBelowShare, result.plan.octaveAboveShare,
                         stretches.empty() ? "-" : stretches.c_str(), result.plan.referenceMoves != nullptr ? 1 : 0);
        }
        return st == Status::ok && (wrote || noAudio) ? 0 : (st == Status::cancelled ? 3 : 4);
    }

    //==============================================================================
    // edit: the note editor's engine path on WAV files (docs/engine.md 15)

    /** The automatic layers under the names NazoriDump edit_compose reads (edit.AutomaticLayers: lay_*, p_*, cfg_*). */
    void dumpLayers (io::ArrayDump& d, const AutomaticLayers& L)
    {
        d.add ("lay_g_full", L.gFull);
        d.add ("lay_lo", L.lo);
        d.add ("lay_hi", L.hi);
        d.addBool ("lay_rigid", L.rigid);
        d.addBool ("lay_rigid_step", L.rigidStep);
        d.add ("lay_step_class", L.stepClass);
        d.add ("lay_slow", L.slow);
        d.add ("lay_fast", L.fast);
        d.add ("lay_wp", L.wp);
        d.addBool ("lay_ok", L.ok);
        d.add ("lay_c", L.c);
        d.add ("lay_r", L.r);
        d.addBool ("lay_voiced_t", L.voicedT);
        d.add ("lay_energy", L.energy);
        d.add ("lay_classes", L.classes);
        d.addScalar ("lay_step", L.step);
        d.addScalar ("lay_feat_hop", L.featHop);
        d.addScalarInt ("lay_gated", L.gated ? 1 : 0);
        d.addScalarInt ("lay_no_reference", L.noReference ? 1 : 0);
        d.addScalar ("lay_K", L.K);
        const planner::Params& p = L.params;
        d.addScalar ("p_timing_amount", p.timingAmount);
        d.addScalar ("p_pitch_amount", p.pitchAmount);
        d.addScalar ("p_detail", p.detail);
        d.addScalarInt ("p_octave_auto", p.octaveAuto ? 1 : 0);
        d.addScalar ("p_transpose_semitones", p.transposeSemitones);
        d.addScalarInt ("p_transpose_is_int", p.transposeGivenAsInt ? 1 : 0);
        d.addScalarInt ("p_match_unison_only", p.matchUnisonOnly ? 1 : 0);
        d.addScalar ("p_max_shift_ms", p.maxShiftMs);
        d.addScalar ("p_timing_tolerance_ms", p.timingToleranceMs);
        d.addScalar ("p_pitch_tolerance_cents", p.pitchToleranceCents);
        d.addString ("p_flexibility", p.flexibility);
        d.addScalarInt ("p_protect", p.protect ? 1 : 0);
        d.addScalar ("p_fine_cents", p.fineCents);
        for (const auto& f : L.config.fields())
            d.addScalar ("cfg_" + f.first, f.second);
    }

    /** Notes under the names of NazoriDump edit_segment's output / edit_compose's input (note_*), with a prefix. */
    void dumpNotes (io::ArrayDump& d, const std::string& prefix, const std::vector<Note>& notes)
    {
        std::vector<double> t0, t1, li, ta, on, ce;
        std::vector<uint8_t> sb, sa;
        std::vector<int64_t> og, run;
        for (const Note& n : notes)
        {
            t0.push_back (n.t0);
            t1.push_back (n.t1);
            li.push_back (n.leadIn);
            ta.push_back (n.tail);
            on.push_back (n.onset);
            ce.push_back (n.centre);
            sb.push_back (n.softBefore ? 1 : 0);
            sa.push_back (n.softAfter ? 1 : 0);
            og.push_back (n.origin);
            run.push_back (n.run);
        }
        d.add (prefix + "t0", t0);
        d.add (prefix + "t1", t1);
        d.add (prefix + "lead_in", li);
        d.add (prefix + "tail", ta);
        d.add (prefix + "onset", on);
        d.add (prefix + "centre", ce);
        d.addBool (prefix + "soft_before", sb);
        d.addBool (prefix + "soft_after", sa);
        d.add (prefix + "origin", og);
        d.add (prefix + "run", run);
    }

    /** float audio as (n,) for one channel or (channels, n), the shape NazoriDump render reads. */
    void dumpAudio (io::ArrayDump& d, const std::string& name, const std::vector<std::vector<float>>& ch)
    {
        if (ch.empty())
            return;
        const auto n = (int64_t) ch[0].size();
        if (ch.size() == 1)
        {
            d.addF32 (name, ch[0].data(), { n });
            return;
        }
        std::vector<float> flat;
        flat.reserve (ch.size() * (size_t) n);
        for (const auto& c : ch)
            flat.insert (flat.end(), c.begin(), c.end());
        d.addF32 (name, flat.data(), { (int64_t) ch.size(), n });
    }

    bool bitsEqual (const std::vector<double>& x, const std::vector<double>& y)
    {
        return x.size() == y.size() && (x.empty() || std::memcmp (x.data(), y.data(), x.size() * sizeof (double)) == 0);
    }

    bool plansEqual (const Plan& x, const Plan& y)
    {
        auto same = [] (double p, double q) { return std::memcmp (&p, &q, sizeof (double)) == 0; };
        return bitsEqual (x.outTime, y.outTime) && bitsEqual (x.shiftCents, y.shiftCents) && bitsEqual (x.gainLin, y.gainLin)
               && bitsEqual (x.formantCents, y.formantCents)
               && x.rigid == y.rigid && same (x.headGapSeconds, y.headGapSeconds)
               && same (x.headLostSeconds, y.headLostSeconds) && same (x.tailGapSeconds, y.tailGapSeconds)
               && same (x.tailLostSeconds, y.tailLostSeconds) && x.state == y.state
               && same (x.referenceOffsetCents, y.referenceOffsetCents) && same (x.edgeFadeSeconds, y.edgeFadeSeconds);
    }

    bool notesEqual (const NoteList& x, const NoteList& y)
    {
        if (x.algorithm != y.algorithm || x.notes.size() != y.notes.size())
            return false;
        for (size_t i = 0; i < x.notes.size(); ++i)
        {
            const Note& p = x.notes[i];
            const Note& q = y.notes[i];
            const double a[6] = { p.t0, p.t1, p.leadIn, p.tail, p.onset, p.centre };
            const double b[6] = { q.t0, q.t1, q.leadIn, q.tail, q.onset, q.centre };
            if (std::memcmp (a, b, sizeof (a)) != 0 || p.softBefore != q.softBefore || p.softAfter != q.softAfter
                || p.origin != q.origin || p.run != q.run)
                return false;
        }
        return true;
    }

    /** The edit report as JSON (orphans as their spans and property bits). */
    std::string reportJson (const EditReport& r, int64_t notes, uint64_t editsHash, const std::string& extra)
    {
        auto num = [] (double v)
        {
            char b[40];
            std::snprintf (b, sizeof (b), "%.17g", v);
            return std::string (b);
        };
        std::string s = "{\n \"bound\": " + std::to_string (r.bound) + ",\n \"notes\": " + std::to_string (notes)
                        + ",\n \"edits_hash\": \"" + hex16 (editsHash) + "\",\n \"orphans\": [";
        for (size_t i = 0; i < r.orphans.size(); ++i)
        {
            const NoteEdit& e = r.orphans[i];
            s += std::string (i ? ", " : "") + "{\"t0\": " + num (e.t0) + ", \"t1\": " + num (e.t1)
                 + ", \"centre_when_edited\": " + num (e.centreWhenEdited) + ", \"set\": " + std::to_string (e.set) + "}";
        }
        s += "],\n \"clamped_anchors\": [";
        for (size_t i = 0; i < r.clampedAnchors.size(); ++i)
            s += std::string (i ? ", " : "") + num (r.clampedAnchors[i]);
        s += "]" + extra + "\n}\n";
        return s;
    }

    /** NazoriCli edit ref.wav tgt.wav edits.json out.wav [options]: what the plug-in does with an edit of a published
        take. 1. correct () without edits, keepLayers (the published render, its plan with layers, its references,
        the notes), 2. correct () with the edits and those references frozen (Job::refs; --no-frozen-refs: none, the
        render's own: the oracle-parity switch; --refs FILE: those) = out.wav (the consolidated render), 3. with
        --region-out FILE: renderRegion from the published render to the edits (the same references) and its patches
        spliced into the published render (the patchwork), --repeat N times (the timings: the first call and the best
        of N). --report FILE: the edit report as JSON; --dump FILE: the engine's inputs and results for the module path
        (check_engine.py part edits); --published-out FILE: the published render; --refs-out FILE: the references. */
    int cmdEdit (const Args& a)
    {
        if (a.positional.size() < 4)
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        if ((! a.job.noReference && ! readWav (a.positional[0], ref)) || ! readWav (a.positional[1], tgt) || ! beside.read (a))
            return 2;
        TakeEdits edits;
        if (! readEdits (a.positional[2], edits))
            return 2;
        RenderRefs refsGiven;
        if (! a.refsPath.empty() && ! readRefs (a.refsPath, refsGiven))
            return 2;
        const auto refPtrs = pointers (ref), tgtPtrs = pointers (tgt);
        const EngineImpl& e = engineFor (a);
        EngineCache cache;
        Job base = a.job;
        if (! a.job.noReference)
            base.reference = takeOf (ref, refPtrs);
        base.target = takeOf (tgt, tgtPtrs);
        base.context = beside.context();
        base.cache = &cache;
        base.renderIdentity = true;
        Analysis refArchived, tgtArchived;
        if (a.archived && ! archivedAnalyses (e, base, refArchived, tgtArchived))
            return 4;

        // 1. the published render: no edits, the layers kept, the region lane's workspace readied
        EditWorkspace workspace;
        Job job0 = base;
        job0.edits = TakeEdits();
        job0.keepLayers = true;
        job0.refs = RenderRefs();
        job0.workspace = &workspace;
        JobResult res0;
        auto t0 = Clock::now();
        Status st = e.correct (job0, res0, nullptr);
        const double msCorrect0 = msSince (t0);
        if (st != Status::ok)
        {
            std::printf ("RESULT status=%s what=published\n", toString (st));
            return 4;
        }
        const RenderRefs published = res0.refs;
        const RenderRefs frozen = ! a.refsPath.empty() ? refsGiven : published;

        // 2. the consolidated render: the edits with the frozen references (or none: --no-frozen-refs)
        Job job1 = base;
        job1.edits = edits;
        job1.keepLayers = true;
        job1.refs = a.noFrozenRefs ? RenderRefs() : frozen;
        JobResult res1;
        t0 = Clock::now();
        st = e.correct (job1, res1, nullptr);
        const double msCorrect1 = msSince (t0);
        if (st != Status::ok)
        {
            std::printf ("RESULT status=%s what=edited\n", toString (st));
            return 4;
        }

        // 3. the region path
        RegionResult rr;
        Status rst = Status::ok;
        double msFirst = 0.0, msBest = 0.0, msSplice = 0.0;
        RegionResult::Timings best;
        std::vector<std::vector<float>> patchwork;
        const bool region = ! a.regionOut.empty();
        if (region)
        {
            RegionJob rj;
            rj.target = base.target;
            rj.context = base.context;
            rj.targetAnalysis = &res0.targetAnalysis;
            rj.referenceAnalysis = base.noReference ? nullptr : &res0.referenceAnalysis;
            rj.alignment = &res0.alignment;
            rj.previous = &res0.plan;
            rj.targetOctaveSpans = res0.targetOctaveSpans;
            rj.notes = edits.boundaries.empty() ? &res1.notes : nullptr;    // those of the same edits; or segmented here
            rj.edits = edits;
            rj.refs = frozen;
            rj.curveStep = base.curveStep;
            rj.numThreads = 1;                                              // the interactive lane: one thread
            rj.workspace = &workspace;
            for (int i = 0; i < a.repeat; ++i)
            {
                RegionResult cur;
                t0 = Clock::now();
                rst = e.renderRegion (rj, cur, nullptr);
                const double ms = msSince (t0);
                if (rst != Status::ok)
                    break;
                if (i == 0)
                {
                    msFirst = ms;
                    msBest = ms;
                    best = cur.ms;
                }
                else if (ms < msBest)
                {
                    msBest = ms;
                    best = cur.ms;
                }
                rr = std::move (cur);
            }
            if (rst == Status::ok)
            {
                patchwork = res0.audio;
                t0 = Clock::now();
                const auto len = (int64_t) (patchwork.empty() ? 0 : patchwork[0].size());
                for (const RegionPatch& p : rr.patches)
                    for (int c = 0; c < (int) patchwork.size(); ++c)
                        splicePatch (patchwork[(size_t) c].data(), 0, len, p, c);
                msSplice = msSince (t0);
            }
        }

        // the outputs
        auto writeOut = [&] (const std::string& path, std::vector<std::vector<float>> audio)
        {
            wav::Audio out;
            out.sampleRate = tgt.sampleRate;
            out.channels = std::move (audio);
            std::string err;
            if (! wav::writeFloat (path, out, err))
            {
                std::printf ("write error: %s\n", err.c_str());
                return false;
            }
            return true;
        };
        bool ok = writeOut (a.positional[3], res1.audio);
        if (ok && ! a.publishedOut.empty())
            ok = writeOut (a.publishedOut, res0.audio);
        if (ok && region && rst == Status::ok)
            ok = writeOut (a.regionOut, patchwork);
        if (ok && ! a.refsOutPath.empty())
            ok = writeRefs (a.refsOutPath, frozen);
        int64_t patchSamples = 0;
        for (const RegionPatch& p : rr.patches)
            patchSamples += p.length();
        if (ok && ! a.reportPath.empty())
        {
            std::string extra = ",\n \"region_patches\": [";
            for (size_t i = 0; i < rr.patches.size(); ++i)
                extra += std::string (i ? ", " : "") + "[" + std::to_string (rr.patches[i].outStart) + ", "
                         + std::to_string (rr.patches[i].length()) + ", " + std::to_string (rr.patches[i].fadeIn) + ", "
                         + std::to_string (rr.patches[i].fadeOut) + "]";
            extra += "]";
            const std::string json = reportJson (res1.editReport, (int64_t) res1.notes.notes.size(), edits.hash(), extra);
            ok = writeFileBytes (a.reportPath, json.data(), json.size());
        }
        if (ok && ! a.dumpPath.empty())
        {
            // the engine's own inputs and results: the module path (NazoriDump edit_compose, then render) runs on them
            io::ArrayDump d;
            if (res0.plan.layers != nullptr)
                dumpLayers (d, *res0.plan.layers);
            dumpNotes (d, "note_", res1.notes.notes);
            dumpNotes (d, "pub_note_", res0.notes.notes);
            d.addString ("edits_json", edit::toJson (edits));
            d.add ("plan_out_time", res0.plan.outTime);                    // the automatic plan (AutomaticPlanView)
            d.add ("plan_shift_cents", res0.plan.shiftCents);
            d.add ("final_out_time", res1.plan.outTime);                    // the engine's composed plan
            d.add ("final_shift_cents", res1.plan.shiftCents);
            d.add ("final_gain_lin", res1.plan.gainLin);
            d.add ("final_formant_cents", res1.plan.formantCents);           // (P2) empty = no formant edit
            d.addScalar ("final_head_gap_s", res1.plan.headGapSeconds);
            d.addScalar ("final_head_lost_s", res1.plan.headLostSeconds);
            d.addScalar ("final_tail_gap_s", res1.plan.tailGapSeconds);
            d.addScalar ("final_tail_lost_s", res1.plan.tailLostSeconds);
            d.addScalarInt ("rep_bound", res1.editReport.bound);
            {
                TakeEdits orphans;
                orphans.notes = res1.editReport.orphans;
                d.addString ("rep_orphans_json", edit::toJson (orphans));
            }
            d.add ("rep_clamped", res1.editReport.clampedAnchors);
            {
                std::vector<int64_t> rn, rs;
                for (const auto& x : res1.editReport.released)
                {
                    rn.push_back (x.first);
                    rs.push_back (x.second);
                }
                d.add ("rep_released_note", rn);
                d.add ("rep_released_side", rs);
            }
            // the render's input (NazoriDump render: the take as the engine's render reads it, the composed plan, the
            // references the engine rendered with)
            const AnalysisData& T = *res1.targetAnalysis.data;
            dumpAudio (d, "x", tgt.channels);
            d.addScalar ("sr", (double) T.sr);
            d.add ("marks", T.marks);
            d.addScalarInt ("marks_fractional", 0);
            d.addScalar ("hop_s", T.f0.hopS);
            d.add ("f0_cents", T.f0.f0Cents);
            d.add ("voicing_prob", T.f0.voicingProb);
            d.add ("classes", T.features.classes);
            d.add ("energy", T.features.energy);
            d.addScalar ("step_s", res1.plan.step);
            d.add ("out_time", res1.plan.outTime);
            d.add ("shift_cents", res1.plan.shiftCents);
            d.addScalar ("edge_fade_s", res1.plan.edgeFadeSeconds);
            if (! res1.plan.formantCents.empty())
                d.add ("formant_cents", res1.plan.formantCents);            // NazoriDump render's formant input
            if (! a.contextPre.empty())
                dumpAudio (d, "context_pre", beside.pre.channels);
            if (! a.contextPost.empty())
                dumpAudio (d, "context_post", beside.post.channels);
            if (res1.refsFrozen)
            {
                d.addScalar ("burst_level_ref_db", res1.refs.burstLevelDb);
                d.addScalarInt ("widest_frame_half_ref", res1.refs.widestFrameHalf);
                d.add ("bursts_given", res1.refs.bursts);
            }
            d.addScalarInt ("refs_frozen", res1.refsFrozen ? 1 : 0);
            // the region path's patches and the plan it composed
            std::vector<int64_t> ps, pl, fi, fo;
            for (const RegionPatch& p : rr.patches)
            {
                ps.push_back (p.outStart);
                pl.push_back (p.length());
                fi.push_back (p.fadeIn);
                fo.push_back (p.fadeOut);
            }
            d.add ("reg_out_start", ps);
            d.add ("reg_len", pl);
            d.add ("reg_fade_in", fi);
            d.add ("reg_fade_out", fo);
            d.addScalarInt ("reg_full_render_needed", rr.fullRenderNeeded ? 1 : 0);
            ok = save (d, a.dumpPath);
        }
        std::string state = toString (res1.state), reason = rr.reason.empty() ? "-" : rr.reason;
        std::replace (state.begin(), state.end(), ' ', '_');
        std::replace (reason.begin(), reason.end(), ' ', '_');
        std::printf ("REPORT bound=%d orphans=%zu clamped=%zu\n", res1.editReport.bound, res1.editReport.orphans.size(),
                     res1.editReport.clampedAnchors.size());
        std::printf ("RESULT status=%s region_status=%s state=%s notes=%zu ghosts=%zu bound=%d orphans=%zu clamped=%zu "
                     "plan_identity0=%d plan_identity1=%d formant=%d layers=%d refs_valid=%d refs_frozen=%d refs_hash=%s "
                     "published_refs_valid=%d edits_hash=%s region=%d full_render_needed=%d reason=%s patches=%zu "
                     "patch_samples=%lld region_plan_equal=%d region_notes_equal=%d ms_correct0=%.1f ms_correct1=%.1f "
                     "ms_region_first=%.3f ms_region_best=%.3f ms_region_notes=%.3f ms_region_edits=%.3f "
                     "ms_region_regions=%.3f ms_region_render=%.3f ms_region_curves=%.3f ms_splice=%.3f repeat=%d "
                     "workspace_mb=%.1f written=%d\n",
                     toString (st), toString (rst), state.c_str(), res1.notes.notes.size(), res1.referenceNotes.size(),
                     res1.editReport.bound, res1.editReport.orphans.size(), res1.editReport.clampedAnchors.size(),
                     res0.plan.isIdentity() ? 1 : 0, res1.plan.isIdentity() ? 1 : 0, res1.plan.formantCents.empty() ? 0 : 1,
                     res1.plan.layers != nullptr ? 1 : 0,
                     res1.refs.valid ? 1 : 0, res1.refsFrozen ? 1 : 0, hex16 (res1.refs.hash()).c_str(),
                     published.valid ? 1 : 0, hex16 (edits.hash()).c_str(), region ? 1 : 0,
                     rr.fullRenderNeeded ? 1 : 0, reason.c_str(), rr.patches.size(), (long long) patchSamples,
                     region && rst == Status::ok && plansEqual (rr.plan, res1.plan) ? 1 : 0,
                     region && rst == Status::ok && notesEqual (rr.notes, res1.notes) ? 1 : 0, msCorrect0, msCorrect1,
                     msFirst, msBest, best.notes, best.edits, best.regions, best.render, best.curves, msSplice, a.repeat,
                     (double) workspace.memoryBytes() / 1048576.0, ok ? 1 : 0);
        return ok && rst == Status::ok ? 0 : 4;
    }

    /** NazoriCli notes ref.wav tgt.wav [--edits FILE] [--rooms all|I,J,...] [--brute] [--dump FILE] [options]:
        correct () with keepLayers (and the edits), then describeNotes for every note and noteFreeRoom for the chosen
        ones; --brute checks each room limit by composing probes (edit::editNotesCommand, applyEdits) of growing size
        until the moved anchor is clamped or something held gives way (binary search to 0.05 ms): the whole move
        (released bounds), the onset with the end fixed and the end with the onset fixed, both ways. Prints the largest
        deviations; exit 0 when every limit is within 1 ms (what is held is reported from 1 ms on). */
    int cmdNotes (const Args& a, const std::string& rooms, bool brute)
    {
        if (a.positional.size() < 2)
            return 1;
        wav::Audio ref, tgt;
        if ((! a.job.noReference && ! readWav (a.positional[0], ref)) || ! readWav (a.positional[1], tgt))
            return 2;
        const auto refPtrs = pointers (ref), tgtPtrs = pointers (tgt);
        Job job = a.job;
        if (! a.job.noReference)
            job.reference = takeOf (ref, refPtrs);
        job.target = takeOf (tgt, tgtPtrs);
        job.keepLayers = true;
        if (! a.editsPath.empty() && ! readEdits (a.editsPath, job.edits))
            return 2;
        const EngineImpl& e = engineFor (a);
        JobResult res;
        if (const Status st = e.correct (job, res, nullptr); st != Status::ok)
        {
            std::printf ("RESULT status=%s what=correct\n", toString (st));
            return 4;
        }
        std::vector<NoteState> states;
        auto t0 = Clock::now();
        const Status sd = e.describeNotes (res.plan, res.notes, job.edits, states);
        const double msDescribe = msSince (t0);
        if (sd != Status::ok)
        {
            std::printf ("RESULT status=%s what=describeNotes\n", toString (sd));
            return 4;
        }
        const auto nNotes = (int64_t) res.notes.notes.size();
        // "all" or I,J,...: note indices
        auto listOf = [nNotes] (const std::string& spec, char sep = ',')
        {
            std::vector<int64_t> v;
            if (spec == "all")
                for (int64_t i = 0; i < nNotes; ++i)
                    v.push_back (i);
            else if (! spec.empty())
            {
                size_t pos = 0;
                while (pos < spec.size())
                {
                    const size_t comma = spec.find (sep, pos);
                    v.push_back (std::atoll (spec.substr (pos, comma == std::string::npos ? std::string::npos : comma - pos).c_str()));
                    pos = comma == std::string::npos ? spec.size() : comma + 1;
                }
            }
            return v;
        };
        const std::vector<int64_t> which = listOf (rooms);
        EditWorkspace ws;
        // how far (s) protected areas and notes with their own timing strength give way in a composition
        auto givesWay = [] (const EditReport& r)
        {
            double x = 0.0;
            for (const edit::EditLimit& l : r.limits)
                if (l.kind == edit::EditLimit::protectedArea || l.kind == edit::EditLimit::timingStrength)
                    x += std::abs (l.amount);
            return x;
        };
        // a probe: note i put at onset / end (output time) as the editor does it; feasible = composed with no clamped
        // anchor and with nothing held that gives way (more than it does now)
        auto feasible = [&] (int64_t i, double onsetOut, double endOut)
        {
            edit::NotePins pins;
            pins.note = i;
            pins.setBits = NoteProp::onsetOut | NoteProp::endOut;
            pins.values.onsetOut = onsetOut;
            pins.values.endOut = endOut;
            const TakeEdits probe = edit::editNotesCommand (job.edits, res.notes.notes, { pins }, &res.plan.outTime,
                                                            res.plan.step);
            Plan p = res.plan;
            EditReport rep;
            const Status s = applyEdits (res.referenceAnalysis, res.targetAnalysis, res.alignment, probe, p, &rep,
                                         &res.notes, &ws);
            return s == Status::ok && rep.clampedAnchors.empty() && givesWay (rep) <= givesWay (res.editReport) + 1.0e-6;
        };
        // the largest d in [0, hi] with ok (d) (ok (0) holds: the note pinned where it plays), to 0.05 ms
        auto search = [&] (const std::function<bool (double)>& ok, double hi)
        {
            double lo = 0.0;
            if (ok (hi))
                return hi;
            while (hi - lo > 0.00005)
            {
                const double mid = 0.5 * (lo + hi);
                (ok (mid) ? lo : hi) = mid;
            }
            return lo;
        };
        double worst[6] = {};
        int64_t worstNote[6] = { -1, -1, -1, -1, -1, -1 };
        int64_t checked = 0, failed = 0;
        std::vector<double> rOn, rEnd, rOwnE, rOwnL, rRelE, rRelL, rOnE, rOnL, rEndE, rEndL;
        std::vector<int64_t> rIdx, rWhy;
        double msRoomMax = 0.0, msRoomSum = 0.0;
        for (const int64_t i : which)
        {
            if (i < 0 || i >= nNotes)
                continue;
            NoteRoom r;
            t0 = Clock::now();
            const Status sr = e.noteFreeRoom (res.plan, res.notes, job.edits, i, r);
            const double msRoom = msSince (t0);
            msRoomMax = std::max (msRoomMax, msRoom);
            msRoomSum += msRoom;
            if (sr != Status::ok)
            {
                std::printf ("RESULT status=%s what=noteFreeRoom note=%lld\n", toString (sr), (long long) i);
                return 4;
            }
            rIdx.push_back (i);
            rOn.push_back (r.onset);
            rEnd.push_back (r.end);
            rOwnE.push_back (r.ownEarliest);
            rOwnL.push_back (r.ownLatest);
            rRelE.push_back (r.releasedEarliest);
            rRelL.push_back (r.releasedLatest);
            rOnE.push_back (r.onsetEarliest);
            rOnL.push_back (r.onsetLatest);
            rEndE.push_back (r.endEarliest);
            rEndL.push_back (r.endLatest);
            for (const RoomKind k : { r.earliestWhy, r.latestWhy, r.onsetEarliestWhy, r.onsetLatestWhy, r.endEarliestWhy,
                                      r.endLatestWhy })
                rWhy.push_back ((int64_t) k);
            if (! brute)
                continue;
            const double on = r.onset, en = r.end, cap = 3.0;
            auto hiOf = [&] (double analytic) { return std::min (cap, std::max (0.0, analytic) + 0.05); };
            const double got[6] = {
                search ([&] (double d) { return feasible (i, on - d, en - d); }, hiOf (on - r.releasedEarliest)),
                search ([&] (double d) { return feasible (i, on + d, en + d); }, hiOf (r.releasedLatest - on)),
                search ([&] (double d) { return feasible (i, on - d, en); }, hiOf (on - r.onsetEarliest)),
                search ([&] (double d) { return feasible (i, on + d, en); }, hiOf (r.onsetLatest - on)),
                search ([&] (double d) { return feasible (i, on, en - d); }, hiOf (en - r.endEarliest)),
                search ([&] (double d) { return feasible (i, on, en + d); }, hiOf (r.endLatest - en)) };
            const double want[6] = { on - r.releasedEarliest, r.releasedLatest - on, on - r.onsetEarliest,
                                     r.onsetLatest - on, en - r.endEarliest, r.endLatest - en };
            bool bad = false;
            for (int j = 0; j < 6; ++j)
            {
                // a limit beyond the search's cap (3 s) counts as the cap
                const double dev = std::abs (std::min (want[j], cap) - got[j]);
                if (dev > worst[j])
                {
                    worst[j] = dev;
                    worstNote[j] = i;
                }
                bad = bad || dev > 0.001;
            }
            ++checked;
            failed += bad ? 1 : 0;
        }
        // the start percentages: 100 exactly where the plan leaves a note's pitch as recorded
        int64_t at100 = 0, voicedNotes = 0;
        double dMin = 1e9, dMax = -1e9, vMin = 1e9, vMax = -1e9;
        for (const NoteState& s : states)
        {
            ++voicedNotes;
            at100 += (s.driftStartPct == 100.0 && s.vibratoStartPct == 100.0) ? 1 : 0;
            dMin = std::min (dMin, s.driftStartPct);
            dMax = std::max (dMax, s.driftStartPct);
            vMin = std::min (vMin, s.vibratoStartPct);
            vMax = std::max (vMax, s.vibratoStartPct);
        }

        // ---- (P2) the reference's key suggestion, attack ranges, the 음정 맞춤 macro, a time handle
        KeySuggestion key;
        NoteList refNotes;
        double msKey = 0.0;
        if (a.key)
        {
            t0 = Clock::now();
            const Status sk = e.suggestKey (res.referenceAnalysis, res.referenceOctaveSpans, res.referenceNotes, key);
            msKey = msSince (t0);
            if (sk != Status::ok)
            {
                std::printf ("RESULT status=%s what=suggestKey\n", toString (sk));
                return 4;
            }
            for (size_t j = 0; j < key.top.size() && ! key.ranking.empty(); ++j)
            {
                std::string name = edit::keyName (key.top[j].tonic, key.top[j].mode);
                std::replace (name.begin(), name.end(), ' ', '_');
                std::printf ("KEY rank=%zu tonic=%d mode=%d score=%.9f mask=%u name=%s\n", j + 1, key.top[j].tonic,
                             key.top[j].mode, key.top[j].score, (unsigned) key.top[j].mask, name.c_str());
            }
            if (key.ranking.empty())
                std::printf ("KEY none (no usable reference note)\n");
            if (! a.dumpPath.empty() && e.segmentNotes (res.referenceAnalysis, res.referenceOctaveSpans, {}, refNotes)
                                            != Status::ok)
                return 4;
        }
        std::vector<int64_t> arNote;
        std::vector<uint8_t> arAvail;
        std::vector<double> arMin, arMax, arNow, arEarl, arLate, arTNow, arTime;
        double msAttackMax = 0.0;
        for (const int64_t i : listOf (a.attack))
        {
            AttackRange r;
            t0 = Clock::now();
            const Status sa = e.attackRange (res.plan, res.notes, job.edits, i, r);
            msAttackMax = std::max (msAttackMax, msSince (t0));
            if (sa != Status::ok)
            {
                std::printf ("RESULT status=%s what=attackRange note=%lld\n", toString (sa), (long long) i);
                return 4;
            }
            arNote.push_back (i);
            arAvail.push_back (r.available ? 1 : 0);
            arMin.push_back (r.alphaMin);
            arMax.push_back (r.alphaMax);
            arNow.push_back (r.alphaNow);
            arEarl.push_back (r.attackEarliest);
            arLate.push_back (r.attackLatest);
            arTNow.push_back (r.attackNow);
            arTime.push_back (r.attackTime);
        }
        PitchMacro macro;
        std::vector<int64_t> macroSel;
        bool macroAll = true;
        std::string macroJson;
        double msMacro = 0.0;
        if (! a.macro.empty())
        {
            // key=value,key=value: centre, drift, target, mask, tuning, transition, include_edited, select (I:J:K)
            size_t pos = 0;
            while (pos < a.macro.size())
            {
                const size_t comma = a.macro.find (',', pos);
                const std::string kv = a.macro.substr (pos, comma == std::string::npos ? std::string::npos : comma - pos);
                pos = comma == std::string::npos ? a.macro.size() : comma + 1;
                const size_t eq = kv.find ('=');
                const std::string k = kv.substr (0, eq), v = eq == std::string::npos ? std::string() : kv.substr (eq + 1);
                if (k == "centre")                  macro.centrePct = std::atof (v.c_str());
                else if (k == "drift")              macro.driftReductionPct = std::atof (v.c_str());
                else if (k == "target")             macro.target = v == "ghost"   ? PitchMacro::Target::ghost
                                                                 : v == "scale" ? PitchMacro::Target::scale
                                                                                : PitchMacro::Target::semitone;
                else if (k == "mask")               { macro.mask = (uint32_t) std::atoll (v.c_str()); macro.hasMask = true; }
                else if (k == "tuning")             macro.tuningCents = std::atof (v.c_str());
                else if (k == "transition")         macro.transition = std::atof (v.c_str());   // "nan": none
                else if (k == "include_edited")     macro.includeEdited = std::atoi (v.c_str()) != 0;
                else if (k == "select")             { macroAll = v == "all"; if (! macroAll) macroSel = listOf (v, ':'); }
                else
                {
                    std::printf ("RESULT status=invalidArgument what=macro_spec key=%s\n", k.c_str());
                    return 1;
                }
            }
            TakeEdits outEdits;
            t0 = Clock::now();
            const Status sm = e.correctPitch (res.plan, res.notes, job.edits, macro, macroAll ? nullptr : &macroSel,
                                              &res.referenceNotes, outEdits);
            msMacro = msSince (t0);
            if (sm != Status::ok)
            {
                std::printf ("RESULT status=%s what=correctPitch\n", toString (sm));
                return 4;
            }
            macroJson = edit::toJson (outEdits);
            if (! a.macroOut.empty() && ! writeFileBytes (a.macroOut, macroJson.data(), macroJson.size()))
                return 2;
            int64_t withFlag = 0;
            for (const NoteEdit& ne : outEdits.notes)
                withFlag += ne.has (NoteProp::macroPitch) ? 1 : 0;
            std::printf ("MACRO edits=%zu macro_flag=%lld ms=%.3f\n", outEdits.notes.size(), (long long) withFlag, msMacro);
        }
        int64_t handleNote = -1;
        double handleT = 0.0, handleU = 0.0;
        std::string handleJson;
        if (! a.handle.empty())
        {
            // I,T,U (U "nan": where T plays now)
            const size_t c1 = a.handle.find (','), c2 = c1 == std::string::npos ? c1 : a.handle.find (',', c1 + 1);
            if (c2 == std::string::npos)
            {
                std::printf ("RESULT status=invalidArgument what=handle_spec\n");
                return 1;
            }
            handleNote = std::atoll (a.handle.substr (0, c1).c_str());
            handleT = std::atof (a.handle.substr (c1 + 1, c2 - c1 - 1).c_str());
            handleU = std::atof (a.handle.substr (c2 + 1).c_str());
            TakeEdits outEdits;
            const Status sh = e.addTimeHandle (res.plan, res.notes, job.edits, handleNote, handleT, handleU, outEdits);
            if (sh != Status::ok)
            {
                std::printf ("RESULT status=%s what=addTimeHandle\n", toString (sh));
                return 4;
            }
            handleJson = edit::toJson (outEdits);
            if (! a.handleOut.empty() && ! writeFileBytes (a.handleOut, handleJson.data(), handleJson.size()))
                return 2;
        }

        if (! a.dumpPath.empty())
        {
            io::ArrayDump d;
            std::vector<double> u0, u1, au0, au1, ce, ace, dsp_, vsp;
            std::vector<int64_t> ed, pin;
            for (const NoteState& s : states)
            {
                u0.push_back (s.u0);
                u1.push_back (s.u1);
                au0.push_back (s.autoU0);
                au1.push_back (s.autoU1);
                ce.push_back (s.centre);
                ace.push_back (s.autoCentre);
                dsp_.push_back (s.driftStartPct);
                vsp.push_back (s.vibratoStartPct);
                ed.push_back (s.edit);
                pin.push_back ((int64_t) s.pinned);
            }
            d.add ("ns_u0", u0);
            d.add ("ns_u1", u1);
            d.add ("ns_auto_u0", au0);
            d.add ("ns_auto_u1", au1);
            d.add ("ns_centre", ce);
            d.add ("ns_auto_centre", ace);
            d.add ("ns_drift_start_pct", dsp_);
            d.add ("ns_vibrato_start_pct", vsp);
            d.add ("ns_edit", ed);
            d.add ("ns_pinned", pin);
            dumpNotes (d, "note_", res.notes.notes);
            d.add ("room_note", rIdx);
            d.add ("room_onset", rOn);
            d.add ("room_end", rEnd);
            d.add ("room_own_earliest", rOwnE);
            d.add ("room_own_latest", rOwnL);
            d.add ("room_released_earliest", rRelE);
            d.add ("room_released_latest", rRelL);
            d.add ("room_onset_earliest", rOnE);
            d.add ("room_onset_latest", rOnL);
            d.add ("room_end_earliest", rEndE);
            d.add ("room_end_latest", rEndL);
            d.add ("room_why", rWhy);
            d.add ("plan_out_time", res.plan.outTime);
            d.add ("plan_shift_cents", res.plan.shiftCents);
            if (res.plan.layers != nullptr)
                dumpLayers (d, *res.plan.layers);
            d.addString ("edits_json", edit::toJson (job.edits));
            // (P2) the note states' P2 properties
            {
                std::vector<uint8_t> ta, mu, mp;
                std::vector<double> ti, at, fo, ga;
                for (const NoteState& s : states)
                {
                    ta.push_back (s.transitionAvailable ? 1 : 0);
                    ti.push_back (s.transitionIn);
                    at.push_back (s.attackSpeed);
                    fo.push_back (s.formantCents);
                    ga.push_back (s.gainDb);
                    mu.push_back (s.muted ? 1 : 0);
                    mp.push_back (s.macroPitch ? 1 : 0);
                }
                d.addBool ("ns_transition_available", ta);
                d.add ("ns_transition_in", ti);
                d.add ("ns_attack_speed", at);
                d.add ("ns_formant_cents", fo);
                d.add ("ns_gain_db", ga);
                d.addBool ("ns_muted", mu);
                d.addBool ("ns_macro_pitch", mp);
            }
            d.add ("plan_formant_cents", res.plan.formantCents);
            // the ghosts (JobResult::referenceNotes): the macro's and the key's input
            {
                std::vector<double> g0, g1, gc;
                for (const GhostNote& g : res.referenceNotes)
                {
                    g0.push_back (g.u0);
                    g1.push_back (g.u1);
                    gc.push_back (g.centre);
                }
                d.add ("ghost_u0", g0);
                d.add ("ghost_u1", g1);
                d.add ("ghost_centre", gc);
            }
            if (a.key)
            {
                // the engine's suggestion and the module's inputs: the reference's segmentation input (kref_), its
                // octave spans and notes
                d.addScalarInt ("key_valid", key.ranking.empty() ? 0 : 1);
                d.addScalarInt ("key_tonic", key.tonic);
                d.addScalarInt ("key_mode", key.mode);
                d.addScalar ("key_tuning", key.tuningCents);
                d.addScalar ("key_score", key.score);
                d.addScalarInt ("key_mask", (int64_t) key.mask);
                std::vector<int64_t> tt, tm, rt, rm;
                std::vector<double> ts, rs, pc (key.pcp.begin(), key.pcp.end());
                for (const KeyCandidate& c : key.top)
                {
                    tt.push_back (c.tonic);
                    tm.push_back (c.mode);
                    ts.push_back (c.score);
                }
                for (const KeyCandidate& c : key.ranking)
                {
                    rt.push_back (c.tonic);
                    rm.push_back (c.mode);
                    rs.push_back (c.score);
                }
                d.add ("key_top_tonic", tt);
                d.add ("key_top_mode", tm);
                d.add ("key_top_score", ts);
                d.add ("key_rank_tonic", rt);
                d.add ("key_rank_mode", rm);
                d.add ("key_rank_score", rs);
                d.add ("key_pcp", pc);
                d.addScalar ("key_ms", msKey);
                const AnalysisData& R = *res.referenceAnalysis.data;
                d.add ("kref_f0_cents", R.f0.f0Cents);
                d.add ("kref_voicing_prob", R.f0.voicingProb);
                d.add ("kref_semitones", R.features.semitones);
                d.add ("kref_classes", R.features.classes);
                d.add ("kref_energy", R.features.energy);
                d.add ("kref_onset", R.features.onset);
                d.addBool ("kref_voiced", R.features.voiced);
                d.addScalar ("kref_f0_hop_s", R.f0.hopS);
                d.addScalar ("kref_feat_hop_s", R.features.hopS);
                d.addScalar ("kref_duration_s", R.durationS);
                d.addScalarInt ("kref_n_samples", R.numSamples);
                d.addScalar ("kref_sr", (double) R.sr);
                std::vector<double> o0, o1, op, of;
                for (const OctaveSpan& s : res.referenceOctaveSpans)
                {
                    o0.push_back (s.t0);
                    o1.push_back (s.t1);
                    op.push_back (s.periodS);
                    of.push_back (s.foldCents);
                }
                d.add ("kref_oct_t0", o0);
                d.add ("kref_oct_t1", o1);
                d.add ("kref_oct_period_s", op);
                d.add ("kref_oct_fold_cents", of);
                dumpNotes (d, "kref_note_", refNotes.notes);
            }
            if (! arNote.empty())
            {
                d.add ("ar_note", arNote);
                d.addBool ("ar_available", arAvail);
                d.add ("ar_min", arMin);
                d.add ("ar_max", arMax);
                d.add ("ar_alpha_now", arNow);
                d.add ("ar_earliest", arEarl);
                d.add ("ar_latest", arLate);
                d.add ("ar_now", arTNow);
                d.add ("ar_time", arTime);
                d.addScalar ("ar_ms_max", msAttackMax);
            }
            if (! a.macro.empty())
            {
                // edit_command correct_pitch's names
                d.addScalar ("centre_pct", macro.centrePct);
                d.addScalar ("drift_reduction_pct", macro.driftReductionPct);
                d.addScalarInt ("target", (int64_t) macro.target);
                d.addScalarInt ("has_mask", macro.hasMask ? 1 : 0);
                d.addScalarInt ("mask", (int64_t) macro.mask);
                d.addScalar ("tuning_cents", macro.tuningCents);
                d.addScalar ("transition", macro.transition);
                d.addScalarInt ("include_edited", macro.includeEdited ? 1 : 0);
                d.add ("selection", macroSel);
                d.addScalarInt ("selection_all", macroAll ? 1 : 0);
                d.addString ("macro_json", macroJson);
                d.addScalar ("macro_ms", msMacro);
            }
            if (! a.handle.empty())
            {
                d.addScalarInt ("handle_i", handleNote);
                d.addScalar ("handle_t_in", handleT);
                d.addScalar ("handle_u_out", handleU);
                d.addString ("handle_json", handleJson);
            }
            if (! save (d, a.dumpPath))
                return 2;
        }
        std::printf ("RESULT status=ok notes=%lld describe_ms=%.3f rooms=%zu room_ms_max=%.3f room_ms_mean=%.3f "
                     "start_100=%lld drift_start_min=%.3f drift_start_max=%.3f vibrato_start_min=%.3f "
                     "vibrato_start_max=%.3f brute=%d checked=%lld failed=%lld dev_whole_earliest_ms=%.4f "
                     "dev_whole_latest_ms=%.4f dev_onset_earliest_ms=%.4f dev_onset_latest_ms=%.4f "
                     "dev_end_earliest_ms=%.4f dev_end_latest_ms=%.4f worst_notes=%lld,%lld,%lld,%lld,%lld,%lld\n",
                     (long long) nNotes, msDescribe, rIdx.size(), msRoomMax, rIdx.empty() ? 0.0 : msRoomSum / (double) rIdx.size(),
                     (long long) at100, dMin, dMax, vMin, vMax, brute ? 1 : 0, (long long) checked, (long long) failed,
                     worst[0] * 1e3, worst[1] * 1e3, worst[2] * 1e3, worst[3] * 1e3, worst[4] * 1e3, worst[5] * 1e3,
                     (long long) worstNote[0], (long long) worstNote[1], (long long) worstNote[2], (long long) worstNote[3],
                     (long long) worstNote[4], (long long) worstNote[5]);
        (void) voicedNotes;
        return failed == 0 ? 0 : 4;
    }

    int cmdAnalyse (const Args& a)
    {
        if (a.positional.size() < 2)
            return 1;
        wav::Audio in;
        ContextAudio beside;
        if (! readWav (a.positional[0], in) || ! beside.read (a))
            return 2;
        const auto ptrs = pointers (in);
        const Take take = takeOf (in, ptrs);
        const EngineImpl& e = engineFor (a);
        Job job = a.job;
        job.context = beside.context();
        AnalyseOptions opt = targetOptions (job);
        io::ArrayDump d;
        Analysis archived;
        if (! a.reusePath.empty())
        {
            std::string bytes;
            if (! readFileBytes (a.reusePath, bytes))
                return 2;
            d.addString ("reuse_status", toString (Analysis::deserialise ((const uint8_t*) bytes.data(), bytes.size(), archived)));
            opt.reuse = &archived;
        }
        Analysis an;
        CountingProgress progress;
        auto t0 = Clock::now();
        Status st = e.analyse (take, an, &progress, opt);
        const double ms = msSince (t0);
        d.addScalar ("ms", ms);
        d.addString ("status", toString (st));
        if (st != Status::ok || an.data == nullptr || an.data->stub)
        {
            save (d, a.positional[1]);
            std::printf ("RESULT status=%s ms=%.1f\n", toString (st), ms);
            return st == Status::ok ? 0 : 4;
        }
        dumpAnalysis (d, "", *an.data);
        d.addScalarInt ("hash_equal", contentHash (take, opt.context) == an.contentHash() ? 1 : 0);
        d.addScalarInt ("memory_bytes", (int64_t) an.memoryBytes());
        d.addScalarInt ("reports", progress.reports);
        d.addScalarInt ("nonmonotonic", progress.nonMonotonic);
        if (a.archive)
        {
            t0 = Clock::now();
            const std::vector<uint8_t> blob = an.serialise();
            const double msSer = msSince (t0);
            Analysis restored;
            t0 = Clock::now();
            const Status ds = Analysis::deserialise (blob.data(), blob.size(), restored);
            const double msDe = msSince (t0);
            d.add ("blob", blob);
            d.addString ("ar_status", toString (ds));
            d.addScalar ("ms_serialise", msSer);
            d.addScalar ("ms_deserialise", msDe);
            if (ds == Status::ok)
            {
                dumpAnalysis (d, "ar_", *restored.data);
                d.addScalarInt ("ar_complete", restored.isComplete() ? 1 : 0);
                const std::vector<uint8_t> again = restored.serialise();
                d.addScalarInt ("ar_reserialised_equal", again == blob ? 1 : 0);
                AnalyseOptions ro = opt;
                ro.reuse = &restored;
                Analysis completed;
                t0 = Clock::now();
                const Status rs = e.analyse (take, completed, nullptr, ro);
                d.addScalar ("ms_restore", msSince (t0));
                d.addString ("re_status", toString (rs));
                if (rs == Status::ok)
                {
                    dumpAnalysis (d, "re_", *completed.data);
                    d.addScalarInt ("re_complete", completed.isComplete() ? 1 : 0);
                    d.addScalarInt ("re_reserialised_equal", completed.serialise() == blob ? 1 : 0);
                }
            }
        }
        if (! save (d, a.positional[1]))
            return 2;
        std::printf ("RESULT status=%s ms=%.1f frames=%zu marks=%zu feature_frames=%zu\n", toString (st), ms,
                     an.data->f0.size(), an.data->marks.size(), an.data->features.n);
        return 0;
    }

    int cmdAlign (const Args& a)
    {
        if (a.positional.size() < 3)
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        if (! readWav (a.positional[0], ref) || ! readWav (a.positional[1], tgt) || ! beside.read (a))
            return 2;
        const auto rp = pointers (ref), tp = pointers (tgt);
        const EngineImpl& e = engineFor (a);
        Job job = a.job;
        job.context = beside.context();
        AnalyseOptions opt;
        opt.numThreads = job.numThreads;
        Analysis ar, at;
        auto t0 = Clock::now();
        Status st = a.archived ? archivedAnalysis (e, takeOf (ref, rp), opt, ar) : e.analyse (takeOf (ref, rp), ar, nullptr, opt);
        const double msRef = msSince (t0);
        opt = targetOptions (job);
        t0 = Clock::now();
        if (st == Status::ok)
            st = a.archived ? archivedAnalysis (e, takeOf (tgt, tp), opt, at) : e.analyse (takeOf (tgt, tp), at, nullptr, opt);
        const double msTgt = msSince (t0);
        Alignment al;
        double msAlign = 0.0;
        if (st == Status::ok)
        {
            CountingProgress progress;
            t0 = Clock::now();
            st = e.align (ar, at, job.offsetSeconds, al, &progress, a.alignOptions, job.referenceExtent);
            msAlign = msSince (t0);
        }
        io::ArrayDump d;
        d.addString ("status", toString (st));
        d.addScalar ("ms_analyse_ref", msRef);
        d.addScalar ("ms_analyse_tgt", msTgt);
        d.addScalar ("ms_align", msAlign);
        if (st == Status::ok)
        {
            dumpAlignment (d, al);
            if (a.analyses && ar.data != nullptr && at.data != nullptr && ! ar.data->stub)
            {
                dumpAnalysis (d, "ref_", *ar.data);
                dumpAnalysis (d, "tgt_", *at.data);
            }
        }
        if (! save (d, a.positional[2]))
            return 2;
        std::printf ("RESULT status=%s ms_analyse_ref=%.1f ms_analyse_tgt=%.1f ms_align=%.1f grid=%zu reason=%s\n",
                     toString (st), msRef, msTgt, msAlign, al.tau.size(), al.reason.empty() ? "-" : al.reason.c_str());
        return st == Status::ok ? 0 : 4;
    }

    int cmdCurves (const Args& a)
    {
        if (a.positional.size() < 3)
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        if (! readWav (a.positional[0], ref) || ! readWav (a.positional[1], tgt) || ! beside.read (a))
            return 2;
        const auto rp = pointers (ref), tp = pointers (tgt);
        Job job = a.job;
        job.reference = takeOf (ref, rp);
        job.target = takeOf (tgt, tp);
        job.context = beside.context();
        Analysis refArchived, tgtArchived;
        if (a.archived && ! archivedAnalyses (engineFor (a), job, refArchived, tgtArchived))
            return 4;
        JobResult r;
        const auto t0 = Clock::now();
        const Status st = engineFor (a).correct (job, r, nullptr);
        const double ms = msSince (t0);
        const std::string& out = a.positional[2];
        if (st == Status::ok)
        {
            if (out.size() > 4 && out.substr (out.size() - 4) == ".csv")
            {
                if (FILE* f = std::fopen (out.c_str(), "w"))
                {
                    std::fprintf (f, "t,reference,target,corrected,displacement,confidence,applied,gain\n");
                    const auto& c = r.curves;
                    for (size_t k = 0; k < c.size(); ++k)
                        std::fprintf (f, "%.6f,%g,%g,%g,%g,%g,%g\n", c.start + (double) k * c.step, c.reference[k],
                                      c.target[k], c.corrected[k], c.displacement[k], c.confidence[k], c.applied[k]);
                    std::fclose (f);
                }
            }
            else
            {
                io::ArrayDump d;
                dumpCurves (d, r.curves);
                dumpAlignment (d, r.alignment);
                d.addScalar ("reference_offset_cents", r.plan.referenceOffsetCents);
                // the plan the curves were drawn from (corrected = target + shift, applied = outTime - t)
                d.addScalar ("plan_step", r.plan.step);
                d.add ("plan_out_time", r.plan.outTime);
                d.add ("plan_shift_cents", r.plan.shiftCents);
                d.addScalarInt ("plan_identity", r.plan.isIdentity() ? 1 : 0);
                d.addScalar ("ms", ms);
                if (! save (d, out))
                    return 2;
            }
        }
        std::printf ("RESULT status=%s ms=%.1f curves=%zu\n", toString (st), ms, r.curves.size());
        return st == Status::ok ? 0 : 4;
    }

    int cmdCache (const Args& a)
    {
        if (a.positional.size() < 2)
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        if (! readWav (a.positional[0], ref) || ! readWav (a.positional[1], tgt) || ! beside.read (a))
            return 2;
        const auto rp = pointers (ref), tp = pointers (tgt);
        EngineCache cache;
        Job base = a.job;
        base.reference = takeOf (ref, rp);
        base.target = takeOf (tgt, tp);
        base.context = beside.context();
        base.cache = &cache;
        struct Run { const char* name; Job job; };
        Run runs[8] = { { "fresh", base }, { "timing", base }, { "flex", base }, { "offset", base },
                        { "events", base }, { "events_same", base }, { "events_moved", base }, { "events_none", base } };
        runs[1].job.params.timingAmount = 0.5;
        runs[2].job.params.timingAmount = 0.5;
        runs[2].job.params.flexibility = Flexibility::wide;
        runs[3].job.params = runs[2].job.params;
        runs[3].job.offsetSeconds = base.offsetSeconds + 0.010;
        const double seconds = (double) tgt.numSamples() / tgt.sampleRate;
        runs[4].job.referenceExtent.spans = runs[5].job.referenceExtent.spans = { { -1.0, 0.4 * seconds }, { 0.6 * seconds, seconds } };
        runs[6].job.referenceExtent.spans = { { -1.0, 0.4 * seconds }, { 0.6 * seconds + 0.001, seconds } };
        bool allOk = true;
        std::vector<std::vector<float>> firstAudio;
        std::vector<double> firstTau;
        for (auto& run : runs)
        {
            JobResult r;
            const auto t0 = Clock::now();
            const Status st = correct (run.job, r, nullptr);
            const double ms = msSince (t0);
            allOk = allOk && st == Status::ok;
            if (firstAudio.empty())
            {
                firstAudio = r.audio;
                firstTau = r.alignment.tau;
            }
            const bool sameTau = r.alignment.tau == firstTau;
            const auto& m = r.ms;
            std::printf ("RUN %s status=%s ms=%.1f reused_ref=%d reused_tgt=%d reused_alignment=%d reused_octave_ref=%d "
                         "reused_octave_tgt=%d same_tau=%d same_audio=%d ms_analyse=%.1f ms_align=%.1f ms_octave=%.1f "
                         "ms_plan=%.1f ms_render=%.1f ms_curves=%.1f\n",
                         run.name, toString (st), ms, r.reused.referenceAnalysis ? 1 : 0, r.reused.targetAnalysis ? 1 : 0,
                         r.reused.alignment ? 1 : 0, r.reused.referenceOctaveSpans ? 1 : 0, r.reused.targetOctaveSpans ? 1 : 0,
                         sameTau ? 1 : 0, r.audio == firstAudio ? 1 : 0, m.analyse, m.align, m.octaveSpans, m.plan, m.render,
                         m.curves);
        }
        const auto s = cache.stats();
        std::printf ("RESULT status=%s analysis_hits=%llu analysis_misses=%llu alignment_hits=%llu alignment_misses=%llu "
                     "analyses=%zu alignments=%zu octave_span_hits=%llu octave_span_misses=%llu\n", allOk ? "ok" : "error",
                     (unsigned long long) s.analysisHits, (unsigned long long) s.analysisMisses,
                     (unsigned long long) s.alignmentHits, (unsigned long long) s.alignmentMisses, s.analyses, s.alignments,
                     (unsigned long long) s.octaveSpanHits, (unsigned long long) s.octaveSpanMisses);
        return allOk ? 0 : 4;
    }

    int cmdCancel (const Args& a)
    {
        if (a.positional.empty() || a.atMs.empty())
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        if (! readWav (a.positional[0], ref) || ! beside.read (a))
            return 2;
        const bool alignStage = a.stage == "align", correctStage = a.stage == "correct";
        if ((alignStage || correctStage) && (a.positional.size() < 2 || ! readWav (a.positional[1], tgt)))
            return 2;
        const auto rp = pointers (ref);
        const auto tp = pointers (tgt);
        Job cj = a.job;
        cj.context = beside.context();
        // stage analyse: ref with the context; align / correct: the target has it
        const AnalyseOptions opt = targetOptions (cj);
        AnalyseOptions plain;
        plain.numThreads = cj.numThreads;
        Analysis ar, at;
        if (alignStage)
            if (analyse (takeOf (ref, rp), ar, nullptr, plain) != Status::ok || analyse (takeOf (tgt, tp), at, nullptr, opt) != Status::ok)
                return 4;
        if (correctStage)
        {
            cj.reference = takeOf (ref, rp);
            cj.target = takeOf (tgt, tp);
        }
        // the uncancelled run first (its duration)
        double full = 0.0;
        {
            Analysis x;
            Alignment al;
            JobResult jr;
            const auto t0 = Clock::now();
            const Status st = correctStage ? correct (cj, jr, nullptr)
                              : alignStage ? align (ar, at, cj.offsetSeconds, al, nullptr, a.alignOptions, cj.referenceExtent)
                                           : analyse (takeOf (ref, rp), x, nullptr, opt);
            full = msSince (t0);
            if (st != Status::ok)
                return 4;
        }
        std::printf ("FULL ms=%.1f\n", full);
        size_t pos = 0;
        double worst = 0.0;
        int n = 0, cancelled = 0;
        while (pos < a.atMs.size())
        {
            const size_t comma = a.atMs.find (',', pos);
            const double atMs = std::atof (a.atMs.substr (pos, comma == std::string::npos ? std::string::npos : comma - pos).c_str());
            pos = comma == std::string::npos ? a.atMs.size() : comma + 1;
            CountingProgress p;
            p.cancelAtMs = atMs;
            Analysis x;
            Alignment al;
            JobResult jr;
            p.start = Clock::now();
            const Status st = correctStage ? correct (cj, jr, &p)
                              : alignStage ? align (ar, at, cj.offsetSeconds, al, &p, a.alignOptions, cj.referenceExtent)
                                           : analyse (takeOf (ref, rp), x, &p, opt);
            const double end = msSince (p.start);
            const double lat = end - atMs;
            ++n;
            if (st == Status::cancelled)
            {
                ++cancelled;
                worst = std::max (worst, lat);
            }
            const bool emptyOut = correctStage ? (jr.audio.empty() && jr.curves.empty() && jr.alignment.tau.empty())
                                  : alignStage ? al.tau.empty() : x.isEmpty();
            std::printf ("CANCEL at_ms=%.1f status=%s returned_ms=%.1f latency_ms=%.1f empty=%d\n", atMs, toString (st), end,
                         st == Status::cancelled ? lat : 0.0, emptyOut ? 1 : 0);
        }
        std::printf ("RESULT status=ok runs=%d cancelled=%d worst_latency_ms=%.1f full_ms=%.1f\n", n, cancelled, worst, full);
        return 0;
    }

    /** correct () with a Progress that records the time between consecutive isCancelled () calls (and from the
        call to the first one, and from the last one to the return): where the engine computes on the calling thread
        without polling. */
    int cmdGaps (const Args& a)
    {
        if (a.positional.size() < 2)
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        if (! readWav (a.positional[0], ref) || ! readWav (a.positional[1], tgt) || ! beside.read (a))
            return 2;
        const auto rp = pointers (ref), tp = pointers (tgt);
        Job job = a.job;
        job.reference = takeOf (ref, rp);
        job.target = takeOf (tgt, tp);
        job.context = beside.context();
        struct Gap { double ms; int stage; double fraction; double at; };
        struct Timing final : Progress
        {
            Clock::time_point last;
            Clock::time_point start;
            Stage stage = Stage::analyse;
            double fraction = 0.0;
            mutable std::vector<Gap> gaps;
            mutable Clock::time_point prev;
            void report (Stage s, double f) noexcept override
            {
                stage = s;
                fraction = f;
            }
            bool isCancelled() const noexcept override
            {
                const auto now = Clock::now();
                gaps.push_back ({ std::chrono::duration<double, std::milli> (now - prev).count(), (int) stage, fraction,
                                  std::chrono::duration<double, std::milli> (now - start).count() });
                prev = now;
                return false;
            }
        } timing;
        timing.start = timing.prev = Clock::now();
        JobResult r;
        const Status st = correct (job, r, &timing);
        const double total = msSince (timing.start);
        timing.gaps.push_back ({ std::chrono::duration<double, std::milli> (Clock::now() - timing.prev).count(), 9, 1.0, total });
        std::vector<Gap> g = timing.gaps;
        std::sort (g.begin(), g.end(), [] (const Gap& x, const Gap& y) { return x.ms > y.ms; });
        static const char* names[] = { "analyse", "align", "plan", "render" };
        for (size_t i = 0; i < std::min<size_t> (8, g.size()); ++i)
            std::printf ("GAP ms=%.1f ending_at_ms=%.1f stage=%s fraction=%.3f\n", g[i].ms, g[i].at,
                         g[i].stage == 9 ? "return" : names[std::max (0, std::min (3, g[i].stage))], g[i].fraction);
        std::printf ("RESULT status=%s ms=%.1f polls=%zu max_gap_ms=%.1f audio=%d\n", toString (st), total,
                     timing.gaps.size(), g.empty() ? 0.0 : g[0].ms, r.audio.empty() ? 0 : 1);
        return st == Status::ok ? 0 : 4;
    }

    //==============================================================================
    // invalid arguments

    struct Battery
    {
        int total = 0, failed = 0;
        void expect (const char* what, Status got, Status want)
        {
            ++total;
            const bool ok = got == want;
            failed += ok ? 0 : 1;
            std::printf ("CHECK %s %s got=%s want=%s\n", ok ? "PASS" : "FAIL", what, toString (got), toString (want));
        }
        void expectTrue (const char* what, bool ok, const std::string& detail = {})
        {
            ++total;
            failed += ok ? 0 : 1;
            std::printf ("CHECK %s %s %s\n", ok ? "PASS" : "FAIL", what, detail.c_str());
        }
    };

    std::vector<float> tone (double sr, double seconds, double f0, uint32_t seed)
    {
        std::mt19937 rng (seed);
        std::normal_distribution<double> noise (0.0, 0.003);
        const auto n = (size_t) std::llround (sr * seconds);
        std::vector<float> x (n);
        double ph = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            const double t = (double) i / sr;
            const double env = (t > 0.1 && t < seconds - 0.1) ? 0.5 : 0.0;
            const double f = f0 * (1.0 + 0.01 * std::sin (2.0 * 3.141592653589793 * 5.0 * t));
            ph += 2.0 * 3.141592653589793 * f / sr;
            double v = 0.0;
            for (int h = 1; h <= 8; ++h)
                v += std::sin (h * ph) / (double) h;
            x[i] = (float) (env * v * 0.3 + noise (rng));
        }
        return x;
    }

    int cmdInvalid()
    {
        Battery b;
        const double sr = 48000.0;
        std::vector<float> x = tone (sr, 1.0, 220.0, 1), y = tone (sr, 1.2, 230.0, 2);
        const float* xp[2] = { x.data(), x.data() };
        const float* yp[1] = { y.data() };
        const Take good { xp, 1, (int64_t) x.size(), sr };
        const Take other { yp, 1, (int64_t) y.size(), sr };
        Analysis a, o;
        b.expect ("analyse a valid take", analyse (good, a), Status::ok);
        b.expect ("analyse another valid take", analyse (other, o), Status::ok);

        // ---- takes
        auto bad = [&] (const char* what, Take t)
        {
            Analysis r;
            b.expect (what, analyse (t, r), Status::invalidArgument);
            b.expectTrue ((std::string (what) + ": output empty").c_str(), r.isEmpty());
        };
        bad ("analyse: no channel pointers", Take { nullptr, 1, 100, sr });
        bad ("analyse: 0 channels", Take { xp, 0, 100, sr });
        bad ("analyse: 65 channels", Take { xp, 65, 100, sr });
        bad ("analyse: negative length", Take { xp, 1, -1, sr });
        const float* nullCh[1] = { nullptr };
        bad ("analyse: null channel", Take { nullCh, 1, 100, sr });
        for (double r : { 0.0, -48000.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                          999.0, 2.0e6 })
        {
            char what[64];
            std::snprintf (what, sizeof what, "analyse: sample rate %g", r);
            bad (what, Take { xp, 1, (int64_t) x.size(), r });
        }
        bad ("analyse: longer than 3 hours (not read)", Take { xp, 1, (int64_t) 1000 * 10801, 1000.0 });
        // non-finite samples: read as 0, as the Python does (analysis.py; DESIGN.md 9), not refused
        for (float v : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity() })
        {
            std::vector<float> z = x;
            z[z.size() / 2] = v;
            const float* zp[1] = { z.data() };
            const std::string what = std::string ("analyse: a ") + (std::isnan (v) ? "NaN" : v > 0 ? "+inf" : "-inf") + " sample";
            Analysis r;
            b.expect ((what + " is analysed (read as 0)").c_str(), analyse (Take { zp, 1, (int64_t) z.size(), sr }, r), Status::ok);
            b.expectTrue ((what + ": complete, one sample counted, its frames silenced").c_str(),
                          r.isComplete() && r.data->featureInfo.nonFiniteSamples == 1 && r.data->featureInfo.silencedFrames > 0,
                          r.isComplete() ? std::to_string (r.data->featureInfo.silencedFrames) + " frames" : "incomplete");
            // the same take with the bad sample in the second channel (the mid is non-finite there)
            const float* zp2[2] = { x.data(), z.data() };
            Analysis r2;
            b.expect ((what + " (2nd channel) is analysed").c_str(), analyse (Take { zp2, 2, (int64_t) z.size(), sr }, r2),
                      Status::ok);
            b.expectTrue ("checkTake (take, true) still reports it", checkTake (Take { zp, 1, (int64_t) z.size(), sr }, true) != nullptr);
        }
        // the content hash: contentHash (take) (one pass) equals what analyse () stores (computed in pieces of 2^20
        // samples with polling), also across piece boundaries and odd lengths, mono and stereo
        {
            const int64_t nLong = (int64_t (1) << 21) + 13;
            std::vector<float> l1 ((size_t) nLong), l2 ((size_t) nLong);
            std::mt19937 rng (11);
            std::uniform_real_distribution<float> u (-0.01f, 0.01f);
            for (int64_t i = 0; i < nLong; ++i)
            {
                l1[(size_t) i] = u (rng);
                l2[(size_t) i] = u (rng);
            }
            const float* lp[2] = { l1.data(), l2.data() };
            struct Never final : Progress
            {
                void report (Stage, double) noexcept override {}
                bool isCancelled() const noexcept override { return false; }
            } never;
            bool same = true;
            std::string detail;
            for (int ch = 1; ch <= 2; ++ch)
                for (const int64_t len : { (int64_t) 7, (int64_t) 31, (int64_t) 33, (int64_t) 48000, (int64_t) 1 << 20,
                                           ((int64_t) 1 << 20) + 1, nLong })
                {
                    const Take tk { lp, ch, len, sr };
                    Analysis an;
                    const Status st = analyse (tk, an, &never);
                    const bool eq = st == Status::ok && an.contentHash() == contentHash (tk) && an.contentHash() != 0;
                    same = same && eq;
                    if (! eq)
                        detail += " ch" + std::to_string (ch) + " n" + std::to_string (len);
                }
            b.expectTrue ("contentHash (take) = Analysis::contentHash () (hash computed in pieces), 14 takes", same, detail);
        }
        {
            Analysis r;
            AnalyseOptions o2;
            o2.numThreads = -1;
            b.expect ("analyse: numThreads -1", analyse (good, r, nullptr, o2), Status::invalidArgument);
        }
        {
            Analysis r;
            b.expect ("analyse: empty take (0 samples) is accepted", analyse (Take { xp, 1, 0, sr }, r), Status::ok);
        }

        // ---- the recording beside the take (AnalyseOptions::context): an event of 1 s, 1 s into a 3 s recording
        const std::vector<float> rec = tone (sr, 3.0, 210.0, 5);
        const int64_t raster = analysisRaster (sr), place = 100 * raster, len = 100 * raster;
        const float* recP[4] = { rec.data(), rec.data() + place, rec.data() + place + len, nullptr };
        const Take event { recP + 1, 1, len, sr };
        RenderContext beside;
        beside.pre = Take { recP, 1, place, sr };
        beside.post = Take { recP + 2, 1, (int64_t) rec.size() - place - len, sr };
        AnalyseOptions withContext;
        withContext.context = &beside;
        Analysis wide, alone;
        {
            bool ok = true;
            std::string detail;
            for (const auto& [rate, want] : { std::pair<double, int64_t> { 44100.0, 441 }, { 48000.0, 480 }, { 22050.0, 441 },
                                              { 96000.0, 960 }, { 8000.0, 80 }, { 11025.0, 441 }, { 44100.4, 441 }, { 1000.0, 10 },
                                              { 0.0, 1 }, { -48000.0, 1 }, { 2.0e9, 1 },
                                              { std::numeric_limits<double>::quiet_NaN(), 1 } })
                if (analysisRaster (rate) != want)
                {
                    ok = false;
                    detail += std::to_string (rate) + ": " + std::to_string (analysisRaster (rate)) + " ";
                }
            b.expectTrue ("analysisRaster: whole feature frames in whole samples; 1 for a rate the engine does not take", ok, detail);
        }
        b.expect ("analyse: with the recording beside the take", analyse (event, wide, nullptr, withContext), Status::ok);
        b.expect ("analyse: the same take alone", analyse (event, alone), Status::ok);
        b.expectTrue ("analyse: ... with it: the take's own length, 0.75 s of recording on either side, another hash than alone",
                      wide.numSamples() == len && wide.isComplete() && wide.data->wide != nullptr
                      && wide.data->wideStart == 75 * raster && wide.data->wideFirst == 75
                      && wide.data->wide->numSamples == len + 2 * 75 * raster && wide.contentHash() != alone.contentHash()
                      && wide.data->features.n == alone.data->features.n && wide.data->f0.size() == alone.data->f0.size());
        {
            const RenderContext none;
            RenderContext tiny;                             // less than one raster step before the take: nothing is read
            tiny.pre = Take { recP, 1, raster - 1, sr };
            AnalyseOptions co;
            for (const RenderContext* c : { &none, (const RenderContext*) &tiny })
            {
                Analysis r;
                co.context = c;
                b.expect ("analyse: a context that adds nothing", analyse (event, r, nullptr, co), Status::ok);
                b.expectTrue ("analyse: ... is the analysis of the take alone", r.contentHash() == alone.contentHash()
                              && contentHash (event, c) == alone.contentHash() && r.serialise() == alone.serialise()
                              && r.data->wide == nullptr);
            }
            const float* twoP[2] = { recP[0], recP[0] };
            std::pair<const char*, RenderContext> badOnes[4] = { { "another channel count", beside }, { "another sample rate", beside },
                                                                 { "a null channel", beside }, { "a negative length", beside } };
            badOnes[0].second.pre = Take { twoP, 2, place, sr };
            badOnes[1].second.post.sampleRate = 44100.0;
            badOnes[2].second.post = Take { recP + 3, 1, 100, sr };
            badOnes[3].second.pre.numSamples = -1;
            for (const auto& [what, c] : badOnes)
            {
                Analysis r;
                co.context = &c;
                b.expect ((std::string ("analyse: a context with ") + what).c_str(), analyse (event, r, nullptr, co),
                          Status::invalidArgument);
                b.expectTrue ((std::string ("contentHash: a context with ") + what + ": 0").c_str(),
                              r.isEmpty() && contentHash (event, &c) == 0);
                b.expect ((std::string ("stub analyse: a context with ") + what).c_str(), stub::analyse (event, r, nullptr, co),
                          Status::invalidArgument);
            }
        }
        {
            // contentHash (take, context) in one call equals what analyse () computes in pieces; it covers what is read
            // of the context (not more) and the take's place in it
            struct Never final : Progress
            {
                void report (Stage, double) noexcept override {}
                bool isCancelled() const noexcept override { return false; }
            } never;
            const float* noiseP[4] = { rec.data(), rec.data() + 7, rec.data() + 40000, rec.data() + 40011 };
            bool same = true;
            std::string detail;
            for (const int64_t before : { (int64_t) 0, raster, (int64_t) 5000, (int64_t) 36000, (int64_t) 40000 })
                for (const int64_t after : { (int64_t) 0, (int64_t) 1, (int64_t) 36000, (int64_t) 90000 })
                    for (const int64_t n : { (int64_t) 33, (int64_t) 4800 })
                    {
                        RenderContext c;
                        c.pre = Take { noiseP, 2, before, sr };
                        c.post = Take { noiseP + 2, 2, after, sr };
                        AnalyseOptions co;
                        co.context = &c;
                        Analysis r;
                        const Take tk { noiseP + 1, 2, n, sr };
                        const bool eq = analyse (tk, r, &never, co) == Status::ok && r.contentHash() == contentHash (tk, &c)
                                        && r.contentHash() != 0 && (r.data->wide != nullptr) == (before >= raster || after > 0);
                        same = same && eq;
                        if (! eq)
                            detail += " " + std::to_string (before) + "/" + std::to_string (n) + "/" + std::to_string (after);
                    }
            b.expectTrue ("contentHash (take, context) = Analysis::contentHash (), 40 takes", same, detail);
            const uint64_t h = contentHash (event, &beside);
            std::vector<float> other2 = rec;
            const float* o2p[3] = { other2.data(), other2.data() + place, other2.data() + place + len };
            RenderContext c2 = beside;
            c2.pre.channels = o2p;
            c2.post.channels = o2p + 2;
            other2[(size_t) (place - 75 * raster - 1)] += 0.25f;           // the last sample that is not read before the take
            other2[(size_t) (place + len + 75 * raster)] += 0.25f;         // the first one that is not read after it
            const bool outside = contentHash (event, &c2) == h;
            other2[(size_t) (place - 75 * raster)] += 0.25f;
            const uint64_t h2 = contentHash (event, &c2);
            other2[(size_t) (place + len + 75 * raster - 1)] += 0.25f;
            const uint64_t h3 = contentHash (event, &c2);
            b.expectTrue ("contentHash: covers the 0.75 s that are read on either side and nothing beyond", outside && h2 != h && h3 != h2);
            // the same stretch of 175 steps with the take at two places in it
            const float* sp[4] = { rec.data(), rec.data() + 74 * raster, rec.data() + 75 * raster, rec.data() + 174 * raster };
            RenderContext a1, a2;
            a1.pre = Take { sp, 1, 74 * raster, sr };
            a1.post = Take { sp + 3, 1, raster, sr };
            a2.pre = Take { sp, 1, 75 * raster, sr };
            const Take e1 { sp + 1, 1, len, sr }, e2 { sp + 2, 1, len, sr };
            b.expectTrue ("contentHash: the same stretch with the take at another place has another hash",
                          contentHash (e1, &a1) != 0 && contentHash (e1, &a1) != contentHash (e2, &a2));
        }

        // ---- align
        Alignment al;
        b.expect ("align a valid pair", align (a, o, 0.0, al), Status::ok);
        Alignment bad1;
        b.expect ("align: empty analyses", align (Analysis(), o, 0.0, bad1), Status::invalidArgument);
        Analysis st;
        stub::analyse (good, st);
        b.expect ("align: a stub analysis", align (st, o, 0.0, bad1), Status::invalidArgument);
        const auto blob = a.serialise();
        Analysis restored;
        b.expect ("deserialise a valid blob", Analysis::deserialise (blob.data(), blob.size(), restored), Status::ok);
        b.expect ("align: an incomplete (restored, not completed) analysis", align (restored, o, 0.0, bad1),
                  Status::invalidArgument);
        b.expect ("align: NaN offset", align (a, o, std::numeric_limits<double>::quiet_NaN(), bad1), Status::invalidArgument);
        b.expect ("align: inf offset", align (a, o, std::numeric_limits<double>::infinity(), bad1), Status::invalidArgument);
        {
            AlignOptions ao;
            ao.method = (AlignMethod) 7;
            b.expect ("align: unknown method", align (a, o, 0.0, bad1, nullptr, ao), Status::invalidArgument);
            ao = AlignOptions();
            ao.flexibility = (Flexibility) 9;
            b.expect ("align: unknown flexibility", align (a, o, 0.0, bad1, nullptr, ao), Status::invalidArgument);
        }
        b.expect ("align: offset 1e12 s (finite): prior map", align (a, o, 1.0e12, bad1), Status::ok);
        {
            // the target with the recording beside it, reference events
            Alignment w1;
            b.expect ("align: a target analysed with its context", align (a, wide, 0.0, w1), Status::ok);
            b.expectTrue ("align: ... the map has the take's own grid", w1.tau.size() == 1001 && w1.confidence.size() == 1001,
                          std::to_string (w1.tau.size()));
            b.expect ("align: such an analysis as the reference", align (wide, a, 0.0, bad1), Status::ok);
            ReferenceExtent e;
            e.spans = { { 0.7, 1.0 }, { -0.2, 0.4 }, { 0.3, 0.5 } };
            b.expect ("align: with reference events", align (a, o, 0.0, bad1, nullptr, {}, e), Status::ok);
            const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
            for (const TimeSpan span : { TimeSpan { nan, 1.0 }, TimeSpan { 0.0, inf }, TimeSpan { 1.0, 0.5 } })
            {
                e.spans = { span };
                b.expect ("align: a reference event with an unusable bound", align (a, o, 0.0, bad1, nullptr, {}, e), Status::invalidArgument);
                b.expect ("stub align: a reference event with an unusable bound", stub::align (st, st, 0.0, bad1, nullptr, {}, e),
                          Status::invalidArgument);
            }
            e.spans.assign (ReferenceExtent::kMaxSpans + 1, TimeSpan { 0.0, 1.0 });
            b.expect ("align: too many reference events", align (a, o, 0.0, bad1, nullptr, {}, e), Status::invalidArgument);
            b.expectTrue ("align: ... output empty", bad1.tau.empty());
        }

        // ---- plan
        Plan pl;
        b.expect ("plan a valid alignment", plan (a, o, al, Params(), pl), Status::ok);
        b.expectTrue ("plan: plan.build_plan's take-level results (state, shares in 0..1, edge fade 8 ms, K a multiple "
                      "of 100 c)", std::isfinite (pl.matchedShare) && pl.matchedShare >= 0.0 && pl.matchedShare <= 1.0
                      && std::isfinite (pl.coveredShare) && pl.edgeFadeSeconds == 0.008
                      && std::fmod (pl.referenceOffsetCents, 100.0) == 0.0,
                      std::string (toString (pl.state)) + " share " + std::to_string (pl.matchedShare) + " K "
                      + std::to_string (pl.referenceOffsetCents) + (pl.isIdentity() ? " identity" : " corrects"));
        {
            // the seam for manual edits: empty edits leave the plan bit for bit; a plan of another take is refused
            Plan pe = pl;
            b.expect ("applyEdits: no edits", applyEdits (a, o, al, TakeEdits(), pe), Status::ok);
            b.expectTrue ("applyEdits: no edits leave the plan bit for bit", pe.outTime == pl.outTime
                          && pe.shiftCents == pl.shiftCents && pe.rigid == pl.rigid && pe.state == pl.state);
            Plan bad2 = pl;
            bad2.outTime.pop_back();
            b.expect ("applyEdits: a plan of another size", applyEdits (a, o, al, TakeEdits(), bad2), Status::invalidArgument);
        }
        {
            // strength 0: the identity (DESIGN.md 6)
            Params p0;
            p0.timingAmount = p0.pitchAmount = 0.0;
            Plan pz;
            b.expect ("plan: strength 0", plan (a, o, al, p0, pz), Status::ok);
            b.expectTrue ("plan: strength 0 is the identity", pz.isIdentity());
        }
        {
            Plan p2;
            Alignment e = al;
            e.tau.clear();
            e.confidence.clear();
            b.expect ("plan: empty alignment", plan (a, o, e, Params(), p2), Status::invalidArgument);
            e = al;
            e.step = 0.002;
            b.expect ("plan: step 2 ms", plan (a, o, e, Params(), p2), Status::invalidArgument);
            e = al;
            e.tau[e.tau.size() / 2] = std::numeric_limits<double>::quiet_NaN();
            b.expect ("plan: NaN in tau", plan (a, o, e, Params(), p2), Status::invalidArgument);
            e = al;
            e.confidence.pop_back();
            b.expect ("plan: confidence shorter than tau", plan (a, o, e, Params(), p2), Status::invalidArgument);
            b.expect ("plan: the alignment of another target", plan (o, a, al, Params(), p2), Status::invalidArgument);
            Params np;
            np.timingAmount = std::numeric_limits<double>::quiet_NaN();
            np.transpose = 1000;
            b.expect ("plan: NaN / out-of-range parameters are clamped", plan (a, o, al, np, p2), Status::ok);
            b.expect ("plan: held edges", plan (a, o, al, Params(), p2, nullptr, {}, true, true), Status::ok);
        }

        // ---- render
        {
            std::vector<float> out (y.size());
            float* op[1] = { out.data() };
            Plan idp = pl;
            for (size_t k = 0; k < idp.outTime.size(); ++k)
            {
                idp.outTime[k] = (double) k * idp.step;
                idp.shiftCents[k] = 0.0;
            }
            b.expect ("render an identity plan", render (other, o, idp, op), Status::ok);
            b.expectTrue ("render: the identity plan copies bit for bit", std::memcmp (out.data(), y.data(), y.size() * 4) == 0);
            b.expect ("render a valid plan", render (other, o, pl, op), Status::ok);
            {
                bool finite = true;
                for (float v : out)
                    finite = finite && std::isfinite (v);
                b.expectTrue ("render: the plan's output is finite and, unless the plan is the identity, not the input",
                              finite && (pl.isIdentity() == (std::memcmp (out.data(), y.data(), y.size() * 4) == 0)));
            }
            b.expect ("render: no output", render (other, o, pl, nullptr), Status::invalidArgument);
            float* nullOut[1] = { nullptr };
            b.expect ("render: null output channel", render (other, o, pl, nullOut), Status::invalidArgument);
            b.expect ("render: the analysis of another take", render (other, a, pl, op), Status::invalidArgument);
            Plan p2 = pl;
            p2.rigid.pop_back();
            b.expect ("render: plan arrays of different lengths", render (other, o, p2, op), Status::invalidArgument);
            p2 = pl;
            p2.outTime[p2.outTime.size() / 2] = std::numeric_limits<double>::infinity();
            b.expect ("render: a non-finite plan", render (other, o, p2, op), Status::invalidArgument);
            p2 = pl;
            p2.outTime[1] = p2.outTime[0];
            b.expect ("render: out_time not increasing", render (other, o, p2, op), Status::invalidArgument);
            b.expect ("render: a take with no channels", render (Take { yp, 0, (int64_t) y.size(), sr }, o, pl, op),
                      Status::invalidArgument);
        }

        // ---- curves
        {
            Curves c;
            b.expect ("makeCurves valid", makeCurves (a, o, al, pl, 0.01, c), Status::ok);
            for (double s : { 0.0, -0.01, std::numeric_limits<double>::quiet_NaN(), 1.0e-9 })
            {
                char what[64];
                std::snprintf (what, sizeof what, "makeCurves: step %g", s);
                b.expect (what, makeCurves (a, o, al, pl, s, c), Status::invalidArgument);
            }
            b.expect ("makeCurves: empty alignment", makeCurves (a, o, Alignment { 0.001 }, pl, 0.01, c),
                      Status::invalidArgument);
            b.expect ("makeCurves: empty analyses", makeCurves (Analysis(), o, al, pl, 0.01, c), Status::invalidArgument);
            // the alignment / plan of another target (another grid size)
            Alignment alOther;
            align (o, a, 0.0, alOther);
            Plan plOther;
            plan (o, a, alOther, Params(), plOther);
            b.expect ("makeCurves: the alignment of another target", makeCurves (a, o, alOther, pl, 0.01, c),
                      Status::invalidArgument);
            b.expect ("makeCurves: the plan of another target", makeCurves (a, o, al, plOther, 0.01, c),
                      Status::invalidArgument);
            Alignment e = al;
            e.confidence.pop_back();
            b.expect ("makeCurves: confidence shorter than tau", makeCurves (a, o, e, pl, 0.01, c), Status::invalidArgument);
            b.expect ("makeCurves: no plan (an empty Plan) is allowed", makeCurves (a, o, al, Plan(), 0.01, c), Status::ok);
        }

        // ---- correct
        {
            Job j;
            j.reference = good;
            j.target = other;
            JobResult r;
            b.expect ("correct valid", correct (j, r), Status::ok);
            b.expectTrue ("correct: output of the take's shape, finite", r.audio.size() == 1 && r.audio[0].size() == y.size()
                          && std::all_of (r.audio[0].begin(), r.audio[0].end(), [] (float v) { return std::isfinite (v); }));
            // strength 0 (DESIGN.md 6): the input bit for bit
            Job j0 = j;
            j0.params.timingAmount = j0.params.pitchAmount = 0.0;
            b.expect ("correct: strength 0", correct (j0, r), Status::ok);
            b.expectTrue ("correct: strength 0 gives the identity plan and the input bit for bit", r.plan.isIdentity()
                          && r.audio.size() == 1 && std::memcmp (r.audio[0].data(), y.data(), y.size() * 4) == 0);
            // the memory budget (Job::memory): asked before both octave checks and the render; a request above it is
            // refused without starting (memoryLimit, the bytes it asked for, nothing rendered)
            {
                LimitBudget tight (1), ample (int64_t (1) << 40);       // ('small' is a macro of windows.h)
                Job jm = j;
                jm.memory = &tight;
                const Status sm = correct (jm, r);
                b.expectTrue ("correct: a request above the budget -> memoryLimit, not started, the bytes reported",
                              sm == Status::memoryLimit && r.memoryNeededBytes > 1 && r.memoryStage == Stage::plan
                              && r.audio.empty() && r.curves.empty() && tight.requests == 1,
                              std::string (toString (sm)) + " " + std::to_string (r.memoryNeededBytes) + " B");
                jm.memory = &ample;
                const Status sb = correct (jm, r);
                b.expectTrue ("correct: within the budget: ok, asked three times (two octave checks, the render)",
                              sb == Status::ok && ample.requests == 3 && ! r.audio.empty(),
                              std::to_string (ample.requests) + " requests, largest " + std::to_string (ample.largest) + " B");
            }
            Job k = j;
            k.offsetSeconds = std::numeric_limits<double>::quiet_NaN();
            b.expect ("correct: NaN offset", correct (k, r), Status::invalidArgument);
            k = j;
            k.target.sampleRate = 0.0;
            b.expect ("correct: target rate 0", correct (k, r), Status::invalidArgument);
            k = j;
            k.targetAnalysis = &a;          // the reference's analysis given as the target's
            b.expect ("correct: a given analysis of another take", correct (k, r), Status::invalidArgument);
            k = j;
            k.targetAnalysis = &restored;   // incomplete
            b.expect ("correct: a given incomplete analysis", correct (k, r), Status::invalidArgument);
            std::vector<float> z = y;
            z[10] = std::numeric_limits<float>::quiet_NaN();
            z[20] = std::numeric_limits<float>::infinity();
            const float* zp[1] = { z.data() };
            k = j;
            k.target = Take { zp, 1, (int64_t) z.size(), sr };
            b.expect ("correct: non-finite samples in the target (read as 0)", correct (k, r), Status::ok);
            b.expectTrue ("correct: ... output finite", r.audio.size() == 1 && r.audio[0].size() == z.size()
                          && std::all_of (r.audio[0].begin(), r.audio[0].end(), [] (float v) { return std::isfinite (v); }));
            k.params.timingAmount = k.params.pitchAmount = 0.0;
            b.expect ("correct: non-finite samples, strength 0", correct (k, r), Status::ok);
            {
                bool finite = r.audio.size() == 1 && r.audio[0].size() == z.size();
                bool sameElsewhere = finite;
                for (size_t i = 0; finite && i < z.size(); ++i)
                {
                    finite = finite && std::isfinite (r.audio[0][i]);
                    if (i != 10 && i != 20)
                        sameElsewhere = sameElsewhere && std::memcmp (&r.audio[0][i], &z[i], 4) == 0;
                }
                b.expectTrue ("correct: ... strength 0: output finite (0 there), every other sample bit for bit",
                              finite && sameElsewhere && r.audio[0][10] == 0.0f && r.audio[0][20] == 0.0f);
            }
            for (double curveSt : { 0.0, -1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 1e-9 })
            {
                k = j;
                k.curveStep = curveSt;
                const auto t0 = Clock::now();
                const Status got = correct (k, r);
                const double ms = msSince (t0);
                char what[96];
                std::snprintf (what, sizeof what, "correct: curve step %g refused before any work", curveSt);
                b.expectTrue (what, got == Status::invalidArgument && ms < 20.0, std::to_string (ms) + " ms");
            }
            k = j0;
            k.renderIdentity = false;
            b.expect ("correct: renderIdentity false", correct (k, r), Status::ok);
            b.expectTrue ("correct: ... identity plan (strength 0), no audio rendered, curves made", r.plan.isIdentity()
                          && r.audio.empty() && ! r.curves.empty());
            k = j;
            k.renderIdentity = false;
            b.expect ("correct: renderIdentity false, strength 1", correct (k, r), Status::ok);
            b.expectTrue ("correct: ... a plan that is not the identity is rendered all the same",
                          r.plan.isIdentity() || r.audio.size() == 1);

            // ---- the context (Job::context, RenderContext): validated, passed to render
            const std::vector<float> pre (4800, 0.25f), post (2400, -0.25f);
            const float* preP[2] = { pre.data(), pre.data() };
            const float* postP[1] = { post.data() };
            k = j0;
            k.context.pre = Take { preP, 1, (int64_t) pre.size(), sr };
            k.context.post = Take { postP, 1, (int64_t) post.size(), sr };
            b.expect ("correct: with a context before and after the take", correct (k, r), Status::ok);
            b.expectTrue ("correct: ... strength 0: the identity plan's output is still the take bit for bit, the shares "
                          "known", r.audio.size() == 1 && std::memcmp (r.audio[0].data(), y.data(), y.size() * 4) == 0
                          && r.plan.state == r.state && std::isfinite (r.plan.matchedShare)
                          && std::isfinite (r.plan.coveredShare));
            k.params = j.params;
            b.expect ("correct: with a context, strength 1", correct (k, r), Status::ok);
            {
                // the target analysed with that context, held edges; without a reference the same analysis
                Job k3 = k;
                k3.analyseContext = k3.holdHead = k3.holdTail = true;
                b.expect ("correct: analysed with the context, held edges", correct (k3, r), Status::ok);
                const uint64_t h = r.targetAnalysis.contentHash();
                b.expectTrue ("correct: ... the target's analysis is that of contentHash (target, context)",
                              h == contentHash (k3.target, &k3.context) && r.targetAnalysis.data->wide != nullptr);
                const auto stored = r.targetAnalysis.serialise();
                Job k4 = k3;
                k4.noReference = true;
                b.expect ("correct: the same take without a reference", correct (k4, r), Status::ok);
                b.expectTrue ("correct: ... has the same analysis, byte for byte", r.targetAnalysis.serialise() == stored);
                b.expect ("stub correct: analysed with the context, held edges", stub::correct (k3, r), Status::ok);
            }
            Job c2 = k;
            c2.context.pre.numChannels = 2;
            b.expect ("correct: a context with another channel count", correct (c2, r), Status::invalidArgument);
            c2 = k;
            c2.context.post.sampleRate = 44100.0;
            b.expect ("correct: a context at another sample rate", correct (c2, r), Status::invalidArgument);
            c2 = k;
            const float* nullP[1] = { nullptr };
            c2.context.pre.channels = nullP;
            b.expect ("correct: a context with a null channel", correct (c2, r), Status::invalidArgument);
            c2 = k;
            c2.context.post.numSamples = -1;
            b.expect ("correct: a context with a negative length", correct (c2, r), Status::invalidArgument);
            c2 = k;
            c2.context.pre = Take { nullptr, 0, 0, 0.0 };
            c2.context.post = Take { postP, 1, 0, 0.0 };
            b.expect ("correct: empty context sides (the source ends at the take)", correct (c2, r), Status::ok);
            b.expect ("stub correct: with empty context sides", stub::correct (c2, r), Status::ok);
            c2 = k;
            c2.context.pre.numChannels = 2;
            b.expect ("stub correct: a context with another channel count", stub::correct (c2, r), Status::invalidArgument);
            {
                Analysis ta;
                analyse (other, ta);
                Alignment al2;
                align (a, ta, 0.0, al2);
                Plan pl2;
                plan (a, ta, al2, Params(), pl2);
                std::vector<float> o2 (y.size());
                float* o2p[1] = { o2.data() };
                RenderContext badContext;
                badContext.pre = Take { preP, 2, (int64_t) pre.size(), sr };
                b.expect ("render: a context with another channel count", render (other, ta, pl2, o2p, 0, -1, nullptr, badContext),
                          Status::invalidArgument);
                b.expect ("render: with a valid context", render (other, ta, pl2, o2p, 0, -1, nullptr, k.context), Status::ok);
            }

            // ---- the reference extent (Job::referenceExtent, ReferenceExtent): validated, passed to plan
            {
                Job e2 = j;
                e2.referenceExtent.spans = { { 0.5, 1.0 }, { -0.2, 0.7 } };
                b.expect ("correct: with a reference extent (overlapping spans)", correct (e2, r), Status::ok);
                b.expect ("stub correct: with a reference extent", stub::correct (e2, r), Status::ok);
                b.expectTrue ("reference extent: overlap counts the union once, contains tests t0 <= t <= t1",
                              std::abs (e2.referenceExtent.overlap (0.0, 2.0) - 1.0) < 1e-12
                              && std::abs (e2.referenceExtent.overlap (0.6, 0.8) - 0.2) < 1e-12
                              && e2.referenceExtent.contains (1.0) && ! e2.referenceExtent.contains (1.0001)
                              && ReferenceExtent().overlap (0.0, 1.0) == 0.0 && ! ReferenceExtent().contains (0.0));
                const double nan = std::numeric_limits<double>::quiet_NaN();
                const std::pair<const char*, TimeSpan> badSpans[] = {
                    { "a NaN bound", { nan, 1.0 } },
                    { "an infinite bound", { 0.0, std::numeric_limits<double>::infinity() } },
                    { "a span ending before it starts", { 1.0, 0.5 } } };
                for (const auto& [what, span] : badSpans)
                {
                    e2.referenceExtent.spans = { span };
                    const std::string w1 = std::string ("correct: a reference extent with ") + what,
                                      w2 = std::string ("stub correct: a reference extent with ") + what,
                                      w3 = std::string ("plan: a reference extent with ") + what;
                    b.expect (w1.c_str(), correct (e2, r), Status::invalidArgument);
                    b.expect (w2.c_str(), stub::correct (e2, r), Status::invalidArgument);
                    Plan p3;
                    b.expect (w3.c_str(), plan (a, o, al, Params(), p3, nullptr, e2.referenceExtent), Status::invalidArgument);
                }
                e2.referenceExtent.spans.assign (ReferenceExtent::kMaxSpans + 1, TimeSpan { 0.0, 1.0 });
                b.expect ("correct: a reference extent with too many spans", correct (e2, r), Status::invalidArgument);
            }
        }

        // ---- archives
        {
            Analysis r;
            b.expect ("deserialise: null", Analysis::deserialise (nullptr, 10, r), Status::invalidArgument);
            b.expect ("deserialise: empty", Analysis::deserialise (blob.data(), 0, r), Status::invalidArgument);
            std::vector<uint8_t> v2 = blob;
            for (const uint8_t version : { 1, 3 })
            {
                v2[4] = version;
                b.expect ("deserialise: another format version (1: before the context)", Analysis::deserialise (v2.data(), v2.size(), r),
                          Status::invalidArgument);
            }
            v2 = blob;
            v2[8] ^= 0x7F;
            b.expect ("deserialise: another analysis code version", Analysis::deserialise (v2.data(), v2.size(), r),
                      Status::invalidArgument);
            // the archive of a take alone and of one with the recording beside it
            struct Case { std::string name; std::vector<uint8_t> blob; Take take; const RenderContext* context; };
            const Case cases[2] = { { "take alone", blob, good, nullptr }, { "with its context", wide.serialise(), event, &beside } };
            for (const Case& cs : cases)
            {
                const std::vector<uint8_t>& whole = cs.blob;
                const std::string tag = " (" + cs.name + ")";
                int truncOk = 0;
                for (size_t n = 0; n < whole.size(); ++n)
                    truncOk += Analysis::deserialise (whole.data(), n, r) == Status::invalidArgument && r.isEmpty() ? 1 : 0;
                b.expectTrue (("deserialise: every truncation refused" + tag).c_str(), truncOk == (int) whole.size(),
                              std::to_string (truncOk) + "/" + std::to_string (whole.size()));
                std::vector<uint8_t> longer = whole;
                longer.push_back (0);
                b.expect (("deserialise: a trailing byte" + tag).c_str(), Analysis::deserialise (longer.data(), longer.size(), r),
                          Status::invalidArgument);
                int flipOk = 0;
                for (size_t i = 0; i < whole.size(); ++i)
                {
                    std::vector<uint8_t> f = whole;
                    f[i] ^= (uint8_t) (1u << (i % 8));
                    flipOk += Analysis::deserialise (f.data(), f.size(), r) == Status::invalidArgument ? 1 : 0;
                }
                b.expectTrue (("deserialise: every single-bit flip refused (checksum / header)" + tag).c_str(),
                              flipOk == (int) whole.size(), std::to_string (flipOk) + "/" + std::to_string (whole.size()));
                // structural fuzz: the payload changed and the checksum made to match (what a bug, not corruption,
                // would write): never a crash; whatever is accepted must be usable
                std::mt19937 rng (7);
                int accepted = 0, usable = 0;
                const int rounds = 3000;
                for (int i = 0; i < rounds; ++i)
                {
                    std::vector<uint8_t> f = whole;
                    const int edits = 1 + (int) (rng() % 4);
                    for (int e2 = 0; e2 < edits; ++e2)
                    {
                        const size_t at = 28 + rng() % (f.size() - 28);
                        if (rng() % 3 == 0 && f.size() > 40)
                            f.erase (f.begin() + (ptrdiff_t) at);
                        else
                            f[at] = (uint8_t) rng();
                    }
                    const uint64_t payload = f.size() - 28;
                    for (int k2 = 0; k2 < 8; ++k2)
                        f[12 + (size_t) k2] = (uint8_t) (payload >> (8 * k2));
                    const uint64_t sum = engine::archiveChecksum (f.data() + 28, f.size() - 28);
                    for (int k2 = 0; k2 < 8; ++k2)
                        f[20 + (size_t) k2] = (uint8_t) (sum >> (8 * k2));
                    if (Analysis::deserialise (f.data(), f.size(), r) == Status::ok)
                    {
                        ++accepted;
                        Analysis c;
                        AnalyseOptions ro;
                        ro.reuse = &r;
                        ro.context = cs.context;
                        // the take of the original blob: a fuzzed hash or rate never matches it, so most fall back to
                        // a full analysis; a match must still complete
                        if (analyse (cs.take, c, nullptr, ro) == Status::ok && c.isComplete())
                            ++usable;
                    }
                }
                b.expectTrue (("deserialise: structural fuzz with a matching checksum, no crash; accepted ones usable" + tag).c_str(),
                              usable == accepted, std::to_string (accepted) + " of " + std::to_string (rounds)
                                                    + " accepted, " + std::to_string (usable) + " usable");
            }
        }
        // ---- crafted archives with a valid checksum
        {
            Analysis r0;
            auto seal = [] (std::vector<uint8_t> f)
            {
                const uint64_t len = f.size() - 28;
                for (int k2 = 0; k2 < 8; ++k2)
                    f[12 + (size_t) k2] = (uint8_t) (len >> (8 * k2));
                const uint64_t cs = engine::archiveChecksum (f.data() + 28, f.size() - 28);
                for (int k2 = 0; k2 < 8; ++k2)
                    f[20 + (size_t) k2] = (uint8_t) (cs >> (8 * k2));
                return f;
            };
            auto u64 = [] (std::vector<uint8_t>& f, uint64_t v) { for (int k2 = 0; k2 < 8; ++k2) f.push_back ((uint8_t) (v >> (8 * k2))); };
            auto varint = [] (std::vector<uint8_t>& f, uint64_t v) { while (v >= 0x80) { f.push_back ((uint8_t) (v | 0x80)); v >>= 7; } f.push_back ((uint8_t) v); };
            auto svarint = [&] (std::vector<uint8_t>& f, int64_t v) { varint (f, ((uint64_t) v << 1) ^ (uint64_t) (v >> 63)); };
            // 'samples' analysed: the take, or the take with 'before' and 'after' samples of recording beside it
            auto head = [&] (double rate, uint64_t samples, uint64_t frames, uint64_t before = 0, uint64_t after = 0)
            {
                std::vector<uint8_t> f = { 'N', 'Z', 'A', 'N', 2, 0, 0, 0, (uint8_t) engine::kAnalysisVersion, 0, 0, 0 };
                f.resize (28, 0);
                uint64_t rb = 0;
                std::memcpy (&rb, &rate, 8);
                u64 (f, rb);
                u64 (f, samples);
                u64 (f, before);
                u64 (f, samples - before - after);
                f.insert (f.end(), { 1, 0, 0, 0 });                 // channels
                u64 (f, 0x1234);                                     // content hash
                const double hop = 0.0025;
                uint64_t hb = 0;
                std::memcpy (&hb, &hop, 8);
                u64 (f, hb);
                u64 (f, frames);
                f.push_back (1);                                     // periodicity on finite frames
                varint (f, 1); f.push_back (0); varint (f, frames);  // voicing: one run of 0
                varint (f, 1); varint (f, frames);                   // finite pattern: all non-finite
                varint (f, 0);                                       // periodicity: no runs (0 finite frames)
                return f;
            };
            // a silent 3-hour take at 1.536 MHz is legitimately tiny: accepted (it allocates what such a take needs)
            const double bigRate = 1536000.0;
            const uint64_t bigN = (uint64_t) (3.0 * 3600.0 * bigRate), bigF = (uint64_t) std::floor ((double) bigN / bigRate / 0.0025 + 1e-9) + 1;
            std::vector<uint8_t> big = head (bigRate, bigN, bigF);
            varint (big, 0);                                         // no marks
            big = seal (big);
            b.expect ("deserialise: a silent 3-hour take (a few bytes) is valid", Analysis::deserialise (big.data(), big.size(), r0), Status::ok);
            // the same with an impossible mark count: refused before anything per frame is allocated (two passes)
            std::vector<uint8_t> bigBad = head (bigRate, bigN, bigF);
            varint (bigBad, (uint64_t) 1 << 40);
            bigBad = seal (bigBad);
            // r0 holds the valid 3-hour analysis (~105 MB): released before the clock starts, so the time is the
            // refusal's alone (freeing it inside the timed call took 25-72 ms on a loaded machine)
            r0 = Analysis();
            const auto t0 = Clock::now();
            const Status s1 = Analysis::deserialise (bigBad.data(), bigBad.size(), r0);
            const double ms = msSince (t0);
            b.expectTrue ("deserialise: ... with 2^40 marks claimed: refused without decoding 4.3 M frames",
                          s1 == Status::invalidArgument && ms < 20.0, std::to_string (ms) + " ms");
            // marks that are not strictly increasing (the same integer mark twice, the fraction going back)
            std::vector<uint8_t> m2 = head (48000.0, 48000, 401);
            varint (m2, 3);
            svarint (m2, 1000); m2.push_back (0);                    // mark 1000
            svarint (m2, -1000); m2.push_back ((uint8_t) (int8_t) -10);   // D = 0: 1000 - 10/256 (backwards)
            svarint (m2, 100); m2.push_back (0);
            m2 = seal (m2);
            b.expect ("deserialise: marks not strictly increasing", Analysis::deserialise (m2.data(), m2.size(), r0),
                      Status::invalidArgument);
            std::vector<uint8_t> m3 = head (48000.0, 48000, 401);
            varint (m3, 2);
            svarint (m3, 1000); m3.push_back (5);
            svarint (m3, -1000); m3.push_back (5);                  // the same mark twice
            m3 = seal (m3);
            b.expect ("deserialise: a mark twice", Analysis::deserialise (m3.data(), m3.size(), r0), Status::invalidArgument);
            std::vector<uint8_t> m4 = head (48000.0, 48000, 401);
            varint (m4, 2);
            svarint (m4, 1000); m4.push_back (5);
            svarint (m4, -1000); m4.push_back (6);                  // the same integer mark, increasing: valid
            m4 = seal (m4);
            b.expect ("deserialise: two marks within one sample, increasing (valid)", Analysis::deserialise (m4.data(), m4.size(), r0),
                      Status::ok);
            // the take's place in its stretch: whole raster steps before it, at most kAnalysisContextSeconds on either side
            struct Place { const char* what; uint64_t samples, before, after; Status want; };
            const Place places[] = {
                { "0.75 s before and after the take (valid)", 120000, 36000, 36000, Status::ok },
                { "only audio after the take (valid)", 48001, 0, 1, Status::ok },
                { "a start off the raster", 120000, 35999, 36000, Status::invalidArgument },
                { "more than 0.75 s before the take", 120480, 36480, 36000, Status::invalidArgument },
                { "more than 0.75 s after the take", 120002, 36000, 36002, Status::invalidArgument },
                { "a take longer than what was analysed", 48000, 480, (uint64_t) -960, Status::invalidArgument },
                { "a negative place", 48000, (uint64_t) -480, 480, Status::invalidArgument } };
            for (const Place& pc : places)
            {
                const auto frames = (uint64_t) std::floor ((double) pc.samples / 48000.0 / 0.0025 + 1e-9) + 1;
                std::vector<uint8_t> f = head (48000.0, pc.samples, frames, pc.before, pc.after);
                varint (f, 0);                                       // no marks
                f = seal (f);
                b.expect ((std::string ("deserialise: ") + pc.what).c_str(), Analysis::deserialise (f.data(), f.size(), r0), pc.want);
                if (pc.want == Status::ok)
                    b.expectTrue ("deserialise: ... the take's own part of it", r0.numSamples() == (int64_t) (pc.samples - pc.before - pc.after)
                                  && r0.data->wide != nullptr && r0.data->wide->numSamples == (int64_t) pc.samples
                                  && (int64_t) r0.data->f0.size() == engine::f0FrameCount (r0.numSamples(), 48000));
            }
        }

        // ---- EngineCache: analyses restored from an archive are not cached
        {
            EngineCache ec;
            Analysis completed;
            AnalyseOptions ro;
            ro.reuse = &restored;
            analyse (good, completed, nullptr, ro);
            ec.putAnalysis (completed);
            const auto st1 = ec.stats();
            ec.putAnalysis (a);
            const auto st2 = ec.stats();
            b.expectTrue ("EngineCache: an analysis completed from an archive is not cached, a fresh one is",
                          completed.isFromArchive() && st1.analyses == 0 && st2.analyses == 1 && st2.bytes >= a.memoryBytes(),
                          std::to_string (st1.analyses) + " / " + std::to_string (st2.analyses) + ", " + std::to_string (st2.bytes) + " bytes");
            EngineCache limited (16, 32, 1);           // a byte limit below one entry: the newest is kept
            limited.putAnalysis (a);
            limited.putAnalysis (o);
            const auto st3 = limited.stats();
            Analysis found;
            b.expectTrue ("EngineCache: over the byte limit the least recently used goes, the newest stays",
                          st3.analyses == 1 && limited.findAnalysis (o.contentHash(), found) && ! limited.findAnalysis (a.contentHash(), found));
        }

        // ---- reuse of an analysis of another take: ignored (analysed from scratch)
        {
            Analysis ra;
            const auto ob = o.serialise();
            Analysis::deserialise (ob.data(), ob.size(), ra);
            Analysis r;
            AnalyseOptions ro;
            ro.reuse = &ra;
            b.expect ("analyse: reuse = the archive of another take", analyse (good, r, nullptr, ro), Status::ok);
            b.expectTrue ("analyse: ... ignored (not from the archive, same result as a fresh analysis)",
                          ! r.isFromArchive() && r.data->f0.f0Cents.size() == a.data->f0.f0Cents.size()
                          && r.serialise() == a.serialise());
            // the archive of the same take with / without its context
            const std::pair<const Analysis*, const RenderContext*> pairs2[] = { { &wide, nullptr }, { &alone, &beside } };
            for (const auto& [from, context] : pairs2)
            {
                const auto bytes = from->serialise();
                b.expect ("deserialise: the archive of the event", Analysis::deserialise (bytes.data(), bytes.size(), ra), Status::ok);
                ro.context = context;
                b.expect ("analyse: reuse = the archive of the same take analysed with another context", analyse (event, r, nullptr, ro),
                          Status::ok);
                b.expectTrue ("analyse: ... ignored", ! r.isFromArchive()
                              && r.serialise() == (context != nullptr ? wide : alone).serialise());
                ro.context = context != nullptr ? nullptr : &beside;
                b.expect ("analyse: reuse = the archive made with this context", analyse (event, r, nullptr, ro), Status::ok);
                b.expectTrue ("analyse: ... used, and archived again it has the same bytes", r.isFromArchive() && r.isComplete()
                              && r.serialise() == bytes && (r.data->wide != nullptr) == (context == nullptr));
            }
        }
        std::printf ("RESULT status=%s checks=%d failed=%d\n", b.failed == 0 ? "ok" : "failed", b.total, b.failed);
        return b.failed == 0 ? 0 : 4;
    }

    //==============================================================================
    /** pipeline.correct's refinement of the plan's take-level state (refineTakeState, what correct () reports in
        JobResult::state), on synthetic takes. */
    int cmdNumbers()
    {
        Battery b;
        auto bits = [] (double x) { uint64_t u; std::memcpy (&u, &x, sizeof u); return u; };
        auto read = [] (const std::string& s, double& x) { return dsp::parseDouble (s.data(), s.data() + s.size(), x); };
        const struct { const char* text; double value; } known[] = {
            { "0", 0.0 }, { "-0", -0.0 }, { "1", 1.0 }, { "-2.5e-3", -0.0025 }, { "0.1", 0.1 }, { "1E+2", 100.0 }, { "123456789012345678901234567890", 1.2345678901234568e29 },
            { "9007199254740993", 9007199254740992.0 }, { "4.9406564584124654e-324", 4.9406564584124654e-324 }, { "1e-400", 0.0 }, { "1.7976931348623157e308", 1.7976931348623157e308 },
            { "1e400", std::numeric_limits<double>::infinity() }, { "-1e400", -std::numeric_limits<double>::infinity() } };
        for (const auto& k : known)
        {
            double x = 7.0;
            const bool ok = read (k.text, x);
            b.expectTrue ((std::string ("reads ") + k.text).c_str(), ok && bits (x) == bits (k.value));
        }
        for (const char* text : { "", "-", "abc", "1x", "1e", "1 " })
        {
            double x = 7.0;
            b.expectTrue ((std::string ("refuses '") + text + "'").c_str(), ! read (text, x) && x == 7.0);
        }
        const struct { double value; const char* text; } shown[] = { { 0.1, "1e-01" }, { 2.0, "2e+00" }, { 1.5, "1.5e+00" }, { -120.25, "-1.2025e+02" }, { 0.30000000000000004, "3.0000000000000004e-01" } };
        for (const auto& s : shown)
            b.expectTrue ((std::string ("writes ") + s.text).c_str(), dsp::shortestScientific (s.value) == s.text, dsp::shortestScientific (s.value));
        std::mt19937_64 rng (5);
        int back = 0, sameRead = 0, sameShown = 0, n = 0;
        while (n < 200000)
        {
            double x;
            uint64_t u = rng();
            if (n % 2 == 1)                             // every other one a decimal of a few digits, as settings are
                x = (double) ((int64_t) (u % 2000001) - 1000000) / (double) (n % 4 == 1 ? 1000 : 64000);
            else
                std::memcpy (&x, &u, sizeof x);
            if (! std::isfinite (x))
                continue;
            ++n;
            const std::string s = dsp::shortestScientific (x);
            double y = 0.0, z = 0.0;
            back += read (s, y) && bits (y) == bits (x) ? 1 : 0;
            char longer[80];                            // more digits than a double has
            std::snprintf (longer, sizeof longer, "%.25e", x);
            sameRead += read (longer, y) && dsp::detail::parseDoubleC (longer, longer + std::strlen (longer), z) && bits (y) == bits (z) && bits (y) == bits (x) ? 1 : 0;
            sameShown += dsp::detail::shortestScientificC (x) == s ? 1 : 0;
        }
        b.expectTrue ("200,000 numbers written and read: the same bits", back == n, std::to_string (back));
        b.expectTrue ("... read from 26 digits, either way: the same bits", sameRead == n, std::to_string (sameRead));
        b.expectTrue ("... written either way: the same text", sameShown == n, std::to_string (sameShown));
        std::printf ("RESULT checks=%d failed=%d\n", b.total, b.failed);
        return b.failed == 0 ? 0 : 1;
    }

    int cmdStates()
    {
        Battery b;
        const double sr = 48000.0;
        const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
        const std::vector<float> zeros ((size_t) sr, 0.0f);
        std::vector<float> x = tone (sr, 1.0, 220.0, 1), neg = x;
        for (auto& v : neg)
            v = -v;
        Analysis none;
        auto take2 = [&] (const std::vector<float>& l, const std::vector<float>& r, const float* (&p)[2])
        {
            p[0] = l.data();
            p[1] = r.data();
            return Take { p, 2, (int64_t) l.size(), sr };
        };
        const float* p[2] = {};
        const float* m[1] = { zeros.data() };
        const Take silentMono { m, 1, (int64_t) zeros.size(), sr };
        auto is = [&] (const char* what, TakeState got, TakeState want)
        {
            b.expectTrue (what, got == want, std::string (toString (got)) + " (want " + toString (want) + ")");
        };
        is ("targetSilent, mono: unchanged (pipeline: a.ndim == 2 only)", refineTakeState (TakeState::targetSilent, silentMono, none),
            TakeState::targetSilent);
        is ("targetSilent, stereo in anti-phase (L = -R): mid mix is silent",
            refineTakeState (TakeState::targetSilent, take2 (x, neg, p), none), TakeState::midMixSilent);
        is ("targetSilent, stereo all zero: target is silent", refineTakeState (TakeState::targetSilent, take2 (zeros, zeros, p), none),
            TakeState::targetSilent);
        std::vector<float> nans (zeros), infs (zeros);
        nans[100] = nan;
        infs[100] = inf;
        is ("targetSilent, stereo with only a NaN sample (nan_to_num: 0): silent",
            refineTakeState (TakeState::targetSilent, take2 (nans, zeros, p), none), TakeState::targetSilent);
        is ("targetSilent, stereo with only an infinite sample (nan_to_num: large): mid mix is silent",
            refineTakeState (TakeState::targetSilent, take2 (infs, zeros, p), none), TakeState::midMixSilent);

        // too short: referenceMismatch on a take shorter than kMinMatchSeconds that has sound (its frame classes)
        const std::vector<float> shortTone (tone (sr, 0.3, 220.0, 3)), shortZeros ((size_t) (0.3 * sr), 0.0f);
        const std::vector<float> longTone (tone (sr, 0.6, 220.0, 4));
        auto analysed = [&] (const std::vector<float>& v, Take& t, const float* (&q)[1])
        {
            q[0] = v.data();
            t = Take { q, 1, (int64_t) v.size(), sr };
            Analysis an;
            analyse (t, an);
            return an;
        };
        const float* q1[1] = {};
        const float* q2[1] = {};
        const float* q3[1] = {};
        Take t1, t2, t3;
        const Analysis a1 = analysed (shortTone, t1, q1), a2 = analysed (shortZeros, t2, q2), a3 = analysed (longTone, t3, q3);
        is ("referenceMismatch, 0.3 s with sound: too short to match", refineTakeState (TakeState::referenceMismatch, t1, a1),
            TakeState::targetTooShort);
        is ("referenceMismatch, 0.3 s of silence: unchanged", refineTakeState (TakeState::referenceMismatch, t2, a2),
            TakeState::referenceMismatch);
        is ("referenceMismatch, 0.6 s with sound (>= 0.5 s): unchanged", refineTakeState (TakeState::referenceMismatch, t3, a3),
            TakeState::referenceMismatch);
        is ("referenceMismatch, no analysis (the stub's): unchanged", refineTakeState (TakeState::referenceMismatch, t1, none),
            TakeState::referenceMismatch);
        for (auto s : { TakeState::ok, TakeState::referenceNotCovering })
            is ((std::string (toString (s)) + ": never refined").c_str(), refineTakeState (s, take2 (x, neg, p), a1), s);

        // Iteration 2b: the alignment's verdicts, before the take's own (pipeline.correct's order)
        Alignment plain, silentRef, noisy, noisyEdge, noisySilent;
        silentRef.referenceSilent = true;
        noisy.noise.present = true;
        noisy.noise.targetSoundBelowFloor = 0.84;
        noisyEdge.noise.present = true;
        noisyEdge.noise.targetSoundBelowFloor = kNoisyBelowFloor;      // not above it
        noisySilent = noisy;
        noisySilent.referenceSilent = true;
        is ("referenceMismatch, reference silent: reference is silent",
            refineTakeState (TakeState::referenceMismatch, t3, a3, silentRef), TakeState::referenceSilent);
        is ("referenceNotCovering, reference silent: reference is silent",
            refineTakeState (TakeState::referenceNotCovering, t3, a3, silentRef), TakeState::referenceSilent);
        is ("referenceMismatch, 84 % of the target's sound below the pair floor: reference too noisy",
            refineTakeState (TakeState::referenceMismatch, t3, a3, noisy), TakeState::referenceTooNoisy);
        is ("referenceMismatch, exactly 25 % below the floor: unchanged (> 0.25 only)",
            refineTakeState (TakeState::referenceMismatch, t3, a3, noisyEdge), TakeState::referenceMismatch);
        is ("referenceMismatch, silent and noisy: reference is silent first",
            refineTakeState (TakeState::referenceMismatch, t3, a3, noisySilent), TakeState::referenceSilent);
        is ("referenceMismatch, 0.3 s with sound, noisy: reference too noisy before too short",
            refineTakeState (TakeState::referenceMismatch, t1, a1, noisy), TakeState::referenceTooNoisy);
        is ("referenceMismatch, 0.3 s with sound, plain alignment: too short to match",
            refineTakeState (TakeState::referenceMismatch, t1, a1, plain), TakeState::targetTooShort);
        is ("referenceNotCovering, noisy: unchanged (too noisy needs referenceMismatch)",
            refineTakeState (TakeState::referenceNotCovering, t3, a3, noisy), TakeState::referenceNotCovering);
        is ("targetSilent, stereo anti-phase, reference silent: mid mix is silent (the 2b rules need a reference state)",
            refineTakeState (TakeState::targetSilent, take2 (x, neg, p), none, noisySilent), TakeState::midMixSilent);
        is ("ok, reference silent and noisy: never refined", refineTakeState (TakeState::ok, t3, a3, noisySilent),
            TakeState::ok);
        b.expectTrue ("the state strings are pipeline.correct's", std::string (toString (TakeState::referenceMismatch)) == "reference does not match"
                      && std::string (toString (TakeState::targetTooShort)) == "target too short to match"
                      && std::string (toString (TakeState::midMixSilent)) == "target mid mix is silent"
                      && std::string (toString (TakeState::referenceNotCovering)) == "reference does not cover the target"
                      && std::string (toString (TakeState::targetSilent)) == "target is silent"
                      && std::string (toString (TakeState::referenceSilent)) == "reference is silent"
                      && std::string (toString (TakeState::referenceTooNoisy)) == "reference too noisy");
        std::printf ("RESULT status=%s checks=%d failed=%d\n", b.failed == 0 ? "ok" : "failed", b.total, b.failed);
        return b.failed == 0 ? 0 : 4;
    }

    //==============================================================================
    /** Two events of the reference that overlap, both edited (makeReferenceMoves): from the later one's start on the target
        follows that one alone, its level included. */
    int cmdOverlap()
    {
        Battery b;
        auto planOf = [] (double seconds, double cents, double gain)
        {
            Plan p;
            const auto n = (size_t) (seconds / p.step) + 1;
            p.outTime.resize (n);
            for (size_t k = 0; k < n; ++k)
                p.outTime[k] = (double) k * p.step;
            p.shiftCents.assign (n, cents);
            if (gain != 1.0)
                p.gainLin.assign (n, gain);
            return p;
        };
        const Plan quiet = planOf (2.0, 100.0, 0.25), plain = planOf (2.0, 50.0, 1.0), half = planOf (2.0, 50.0, 0.5);
        auto look = [&] (const char* what, const EditedReference& later, double gain)
        {
            const auto m = makeReferenceMoves ({ { &quiet, 0.0, true }, later }, 4.0);
            const bool made = m != nullptr && m->gain.size() == m->cents.size() && m->cents.size() > 3500;
            const double g0 = made ? m->gain[500] : 0.0, g1 = made ? m->gain[1500] : 0.0, g2 = made ? m->gain[2500] : 0.0,
                         g3 = made ? m->gain[3500] : 0.0;
            b.expectTrue (what, made && g0 == 0.25 && m->cents[500] == 100.0 && g1 == gain && m->cents[1500] == 50.0 && g2 == gain && g3 == 1.0,
                          "gain " + std::to_string (g0) + " before, " + std::to_string (g1) + " where both are, " + std::to_string (g2)
                              + " after, " + std::to_string (g3) + " beyond (wanted 0.25, " + std::to_string (gain) + ", " + std::to_string (gain) + ", 1)");
        };
        look ("a quieter event under a later one without a gain of its own", { &plain, 1.0, true }, 1.0);
        look ("... under one with its own gain", { &half, 1.0, true }, 0.5);
        look ("... under one whose gain is not followed", { &half, 1.0, false }, 1.0);
        std::printf ("RESULT status=%s checks=%d failed=%d\n", b.failed == 0 ? "ok" : "failed", b.total, b.failed);
        return b.failed == 0 ? 0 : 4;
    }

    //==============================================================================
    /** A sung line: notes (cents over f0, seconds) of 24 harmonics with two formants and vibrato, each with a pause of 60 ms after
        it; 'detune' cents beside them, 'late' seconds; the highest peak at 'peak'. */
    std::vector<float> sungLine (double sr, const std::vector<std::pair<double, double>>& notes, double f0, double detune, double late,
                                 double peak)
    {
        const double pi = 3.141592653589793;
        double seconds = 0.4;
        for (const auto& note : notes)
            seconds += note.second + 0.06;
        std::vector<double> y ((size_t) std::llround (sr * seconds), 0.0);
        double at = 0.2 + late, phase = 0.0, most = 1e-9;
        for (const auto& note : notes)
        {
            for (auto i = (size_t) std::max (0.0, at * sr); i < y.size() && (double) i < (at + note.second) * sr; ++i)
            {
                const double t = (double) i / sr - at, left = note.second - t;
                const double f = f0 * std::pow (2.0, (note.first + detune + 25.0 * std::sin (2.0 * pi * 5.5 * t) * std::min (1.0, t / 0.2)) / 1200.0);
                phase = std::fmod (phase + f / sr, 1.0);
                double v = 0.0;
                for (int h = 1; h <= 24 && h * f < 0.45 * sr; ++h)
                {
                    const double a = (h * f - 700.0) / 200.0, c = (h * f - 1200.0) / 250.0;
                    v += (1.0 + 2.5 * std::exp (-a * a) + 1.5 * std::exp (-c * c)) / (double) h * std::sin (2.0 * pi * h * phase);
                }
                y[i] = v * std::min (1.0, t / 0.02) * std::min (1.0, left / 0.03);
                most = std::max (most, std::fabs (y[i]));
            }
            at += note.second + 0.06;
        }
        std::mt19937 rng (3);
        std::vector<float> out (y.size());
        for (size_t i = 0; i < y.size(); ++i)
            out[i] = (float) (y[i] * peak / most + 2e-4 * ((double) (rng() % 2001) / 1000.0 - 1.0));
        return out;
    }

    /** The level match and the rendered sound: a quiet take against a loud reference, whose peaks the renderer moves and changes
        (most with a transposition down). */
    int cmdCeiling()
    {
        Battery b;
        constexpr double kCeiling = 0.891250938;                    // -1 dBFS
        const double sr = 44100.0;
        const std::vector<std::pair<double, double>> verse { { 0, 0.5 }, { 200, 0.35 }, { 400, 0.45 }, { 500, 0.3 }, { 700, 0.6 }, { 400, 0.35 }, { 200, 0.3 }, { 0, 0.7 } };
        std::vector<std::pair<double, double>> line;
        for (int k = 0; k < 3; ++k)
            line.insert (line.end(), verse.begin(), verse.end());
        const std::vector<float> loud = sungLine (sr, line, 220.0, 0.0, 0.0, 0.98), quiet = sungLine (sr, line, 220.0, -45.0, 0.05, 0.30);
        const float* r[1] = { loud.data() };
        const float* t[1] = { quiet.data() };
        const Take reference { r, 1, (int64_t) loud.size(), sr }, target { t, 1, (int64_t) quiet.size(), sr };
        auto text = [] (const char* format, double x, double y)
        {
            char s[160];
            std::snprintf (s, sizeof s, format, x, y);
            return std::string (s);
        };
        auto furthest = [] (const std::vector<std::vector<float>>& x, const std::vector<std::vector<float>>& y)
        {
            double d = x.size() == y.size() ? 0.0 : 9.0;
            for (size_t c = 0; c < x.size() && c < y.size(); ++c)
                for (size_t i = 0; i < x[c].size(); ++i)
                    d = std::max (d, std::fabs ((double) x[c][i] - y[c][i]));
            return d;
        };
        auto gainsApart = [] (const Plan& x, const Plan& y)
        {
            double d = x.gainLin.size() == y.gainLin.size() ? 0.0 : 9.0;
            for (size_t k = 0; k < x.gainLin.size() && k < y.gainLin.size(); ++k)
                d = std::max (d, std::fabs (x.gainLin[k] - y.gainLin[k]));
            return d;
        };
        auto spliced = [] (std::vector<std::vector<float>> audio, const std::vector<RegionPatch>& patches)
        {
            for (const auto& p : patches)
                for (size_t c = 0; c < audio.size(); ++c)
                    splicePatch (audio[c].data(), 0, (int64_t) audio[c].size(), p, (int) c);
            return audio;
        };
        for (const int transpose : { 0, -2, -5, 5 })
        {
            const std::string at = "transposed by " + std::to_string (transpose) + ": ";
            Job job;
            job.reference = reference;
            job.target = target;
            job.params.transpose = transpose;
            job.keepLayers = true;
            JobResult with, without;
            Status s = correct (job, with);
            const Analysis ra = with.referenceAnalysis, ta = with.targetAnalysis;
            job.referenceAnalysis = &ra;
            job.targetAnalysis = &ta;
            Job off = job;
            off.params.levelAmount = 0.0;
            if (s == Status::ok)
                s = correct (off, without);
            b.expect ((at + "the renders").c_str(), s, Status::ok);
            if (s != Status::ok || with.audio.empty() || without.audio.empty() || with.plan.layers == nullptr || with.plan.layers->level.empty())
                continue;
            const auto& level = with.plan.layers->level;
            double over = 0.0, below = 0.0, peak = 0.0, plain = 0.0;
            for (size_t i = 0; i < with.audio[0].size(); ++i)
            {
                const double x = std::fabs (with.audio[0][i]), y = std::fabs (without.audio[0][i]);
                over = std::max (over, x - std::max (kCeiling * 1.0003, y + 1e-6));
                below = std::max (below, y - x);
                peak = std::max (peak, x);
                plain = std::max (plain, y);
            }
            b.expectTrue ((at + "the take is raised by 6 dB or more").c_str(), *std::max_element (level.begin(), level.end()) > 2.0
                          && *std::min_element (level.begin(), level.end()) >= 1.0, text ("(%.2f .. %.2f)", *std::min_element (level.begin(), level.end()), *std::max_element (level.begin(), level.end())));
            b.expectTrue ((at + "no sample is lifted above -1 dBFS").c_str(), ! (over > 0.0), text ("(peak %+.2f dBFS, without the level match %+.2f)", 20.0 * std::log10 (peak), 20.0 * std::log10 (plain)));
            b.expectTrue ((at + "none is below what it is without the level match").c_str(), ! (below > 1e-6), text ("(%.2g of %.2f)", below, plain));

            // an edit's patches against the full render with the edit, there and back
            TakeEdits edits;
            for (const size_t i : { (size_t) 1, (size_t) 4 })
                if (i < with.notes.notes.size())
                {
                    const Note& note = with.notes.notes[i];
                    NoteEdit e;
                    e.t0 = note.t0;
                    e.t1 = note.t1;
                    e.centreWhenEdited = note.centre;
                    e.set = i == 1 ? NoteProp::centre : NoteProp::gain;
                    e.centre = note.centre - 250.0;
                    e.gainDb = 2.0;
                    edits.notes.push_back (e);
                }
            Job edited = job;
            edited.edits = edits;
            edited.refs = with.refs;
            JobResult full;
            b.expect ((at + "the take with two edits").c_str(), correct (edited, full), Status::ok);
            RegionJob region;
            region.target = target;
            region.targetAnalysis = &ta;
            region.referenceAnalysis = &ra;
            region.alignment = &with.alignment;
            region.previous = &with.plan;
            region.targetOctaveSpans = with.targetOctaveSpans;
            region.edits = edits;
            region.refs = with.refs;
            RegionResult there, back;
            b.expect ((at + "the edit as patches").c_str(), renderRegion (region, there), Status::ok);
            const auto patched = spliced (with.audio, there.patches);
            b.expectTrue ((at + "the patches are the full render").c_str(), ! there.fullRenderNeeded && ! there.patches.empty() && furthest (patched, full.audio) < 2e-5
                          && gainsApart (there.plan, full.plan) < 1e-5, text ("(%.2g, gains %.2g)", furthest (patched, full.audio), gainsApart (there.plan, full.plan)));
            region.previous = &there.plan;
            region.edits = TakeEdits();
            b.expect ((at + "the edit undone as patches").c_str(), renderRegion (region, back), Status::ok);
            const auto undone = spliced (patched, back.patches);
            b.expectTrue ((at + "... is the first render again").c_str(), ! back.fullRenderNeeded && furthest (undone, with.audio) < 2e-5 && gainsApart (back.plan, with.plan) < 1e-5,
                          text ("(%.2g, gains %.2g)", furthest (undone, with.audio), gainsApart (back.plan, with.plan)));

            // a note of the reference edited by hand: the target follows, as patches of its published render and in full
            Job alone;
            alone.target = reference;
            alone.targetAnalysis = &ra;
            alone.noReference = true;
            alone.keepLayers = true;
            alone.planOnly = true;
            JobResult own;
            b.expect ((at + "the reference's notes").c_str(), correct (alone, own), Status::ok);
            if (own.notes.notes.size() < 5)
                continue;
            const Note& note = own.notes.notes[4];
            NoteEdit e;
            e.t0 = note.t0;
            e.t1 = note.t1;
            e.centreWhenEdited = note.centre;
            e.set = NoteProp::centre | NoteProp::gain;
            e.centre = note.centre - 200.0;
            e.gainDb = 3.0;
            alone.edits.notes.push_back (e);
            b.expect ((at + "the reference edited").c_str(), correct (alone, own), Status::ok);
            Job follows = job;
            follows.referenceMoves = makeReferenceMoves ({ { &own.plan, 0.0, true } }, reference.duration());
            follows.refs = with.refs;
            JobResult whole, part;
            b.expect ((at + "the target follows").c_str(), correct (follows, whole), Status::ok);
            follows.published = &with.plan;
            b.expect ((at + "... as patches").c_str(), correct (follows, part), Status::ok);
            const auto followed = spliced (with.audio, part.patches);
            b.expectTrue ((at + "... which are the full render").c_str(), part.patched && furthest (followed, whole.audio) < 2e-5 && gainsApart (part.plan, whole.plan) < 1e-5,
                          text ("(%.2g, gains %.2g)", part.patched ? furthest (followed, whole.audio) : 9.0, gainsApart (part.plan, whole.plan)));
        }
        std::printf ("RESULT status=%s checks=%d failed=%d\n", b.failed == 0 ? "ok" : "failed", b.total, b.failed);
        return b.failed == 0 ? 0 : 4;
    }

    //==============================================================================
    /** What the editor draws where the pitch tracker is an octave off and the plan knows it (OctaveSpan): a voice below the
        tracker's range whose odd harmonics are weak. Of the target alone too, and after an edit. */
    int cmdFolds()
    {
        Battery b;
        const double sr = 44100.0, pi = 3.141592653589793;
        const double cents[] = { 0, 200, 400, 200 };
        auto sung = [&] (double detune, double odd)
        {
            std::vector<float> x ((size_t) (4.0 * sr));
            double phase = 0.0;
            for (size_t i = 0; i < x.size(); ++i)
            {
                const double t = (double) i / sr, in = t - std::floor (t);
                if (in < 0.1 || in > 0.9)
                    continue;
                phase = std::fmod (phase + 36.0 * std::pow (2.0, (cents[(size_t) t] + detune) / 1200.0) / sr, 1.0);
                double v = 0.0;
                for (int h = 1; h <= 30; ++h)
                    v += (h % 2 != 0 ? odd : 1.0) / (double) h * std::sin (2.0 * pi * h * phase + 0.3 * h * h);
                x[i] = (float) (0.15 * v * std::min (1.0, std::min (in - 0.1, 0.9 - in) / 0.03));
            }
            return x;
        };
        // (the tracker finds no pitch at all in the full tone: nothing to compare the target with)
        const std::vector<float> one = sung (0.0, 0.25), full = sung (0.0, 1.0), two = sung (-40.0, 0.25);
        const float* r[1] = { one.data() };
        const float* f[1] = { full.data() };
        const float* t[1] = { two.data() };
        Job job;
        job.target = Take { t, 1, (int64_t) two.size(), sr };
        job.keepLayers = true;
        for (const int which : { 0, 1, 2 })
        {
            const bool alone = which == 1, compared = which == 0;
            const std::string at = which == 0 ? "a pair: " : which == 1 ? "a take without a reference: " : "a reference without a pitch: ";
            job.reference = Take { which == 2 ? f : r, 1, (int64_t) one.size(), sr };
            job.noReference = alone;
            JobResult res;
            const Status s = correct (job, res);
            b.expect ((at + "corrected").c_str(), s, Status::ok);
            if (s != Status::ok || res.plan.layers == nullptr || res.notes.notes.empty() || res.audio.empty())
                continue;
            const auto& track = res.targetAnalysis.data->f0;
            auto look = [&] (const std::string& what, const Plan& plan, const Curves& c, const std::vector<float>* audio)
            {
                const AutomaticLayers& L = *plan.layers;
                const auto every = (size_t) std::llround (c.step / plan.step);
                int up = 0, points = 0, target = 0, corrected = 0, reference = 0, seen = 0, offNote = 0;
                double atPeriod = 0.0, atHalf = 0.0;
                for (size_t k = 0; k < c.size() && k * every < L.c.size(); ++k)
                {
                    const size_t g = k * every, frame = (size_t) std::llround ((double) k * c.step / track.hopS);
                    if (! std::isfinite (c.target[k]) || frame >= track.size())
                        continue;
                    ++points;
                    const double truth = 6900.0 + 1200.0 * std::log2 (36.0 / 440.0) + cents[std::min<size_t> (3, (size_t) ((double) k * c.step))] - 40.0;
                    up += std::fabs (track.f0Cents[frame] - 1200.0 - truth) < 100.0 ? 1 : 0;
                    target += std::fabs (c.target[k] - L.c[g]) < 1.0 ? 1 : 0;
                    corrected += std::fabs (c.corrected[k] - L.c[g] - plan.shiftCents[g]) < 1.0 ? 1 : 0;
                    reference += alone ? std::isnan (c.reference[k]) : std::fabs (c.reference[k] - L.r[g]) < 1.0;
                    for (const Note& n : res.notes.notes)
                        if ((double) k * c.step > n.t0 && (double) k * c.step < n.t1)
                            offNote += std::fabs (c.target[k] - n.centre) > 100.0 ? 1 : 0;
                    // the sound where the corrected pitch is drawn repeats at that pitch, not at the octave above it
                    const double period = sr / (440.0 * std::pow (2.0, ((double) c.corrected[k] - 6900.0) / 1200.0));
                    const auto q = (int64_t) std::llround (((double) k * c.step + c.applied[k]) * sr), lag = (int64_t) std::llround (period), n = 2 * lag;
                    if (audio == nullptr || q < n || q + n + lag >= (int64_t) audio->size())
                        continue;
                    auto alike = [&] (int64_t d)
                    {
                        double xy = 0.0, xx = 0.0, yy = 0.0;
                        for (int64_t i = q - n / 2; i < q + n / 2; ++i)
                        {
                            const double x = (*audio)[(size_t) i], y = (*audio)[(size_t) (i + d)];
                            xy += x * y;
                            xx += x * x;
                            yy += y * y;
                        }
                        return xx > 0.0 && yy > 0.0 ? xy / std::sqrt (xx * yy) : 0.0;
                    };
                    const double whole = alike (lag), half = alike (lag / 2);
                    if (whole != 0.0)
                    {
                        atPeriod += whole;
                        atHalf += half;
                        ++seen;
                    }
                }
                b.expectTrue ((at + what + "the tracker is an octave up").c_str(), points > 200 && up >= points - 4, std::to_string (up) + " of " + std::to_string (points) + " points");
                if (compared || alone)
                    b.expectTrue ((at + what + "the pitch of the take, the corrected one and the reference's are drawn where the plan has them").c_str(),
                                  target >= points - 8 && corrected >= points - 8 && reference >= points - 8,   // (a note's ends are not compared: folded with it)
                                  std::to_string (target) + ", " + std::to_string (corrected) + ", " + std::to_string (reference) + " of " + std::to_string (points) + " points");
                b.expectTrue ((at + what + "... on the notes").c_str(), offNote == 0, std::to_string (offNote) + " points beside them");
                if (audio != nullptr)
                {
                    char text[120];
                    std::snprintf (text, sizeof text, "(%.3f at the drawn period, %.3f at half of it)", atPeriod / std::max (1, seen), atHalf / std::max (1, seen));
                    b.expectTrue ((at + what + "... and where the sound is").c_str(), seen > 150 && atPeriod > 0.97 * seen && atPeriod > atHalf + 0.03 * seen, text);
                }
            };
            look ("", res.plan, res.curves, &res.audio[0]);
            const Note& note = res.notes.notes[res.notes.notes.size() / 2];
            RegionJob region;
            region.target = job.target;
            region.targetAnalysis = &res.targetAnalysis;
            region.referenceAnalysis = alone ? nullptr : &res.referenceAnalysis;
            region.alignment = &res.alignment;
            region.previous = &res.plan;
            region.targetOctaveSpans = res.targetOctaveSpans;
            region.refs = res.refs;
            NoteEdit e;
            e.t0 = note.t0;
            e.t1 = note.t1;
            e.centreWhenEdited = note.centre;
            e.set = NoteProp::centre;
            e.centre = note.centre + 300.0;
            region.edits.notes.push_back (e);
            RegionResult moved;
            b.expect ((at + "a note moved").c_str(), renderRegion (region, moved), Status::ok);
            if (moved.plan.layers != nullptr)
                look ("a note moved: ", moved.plan, moved.curves, nullptr);
        }
        std::printf ("RESULT status=%s checks=%d failed=%d\n", b.failed == 0 ? "ok" : "failed", b.total, b.failed);
        return b.failed == 0 ? 0 : 4;
    }

    //==============================================================================
    /** What reopening a song costs with the analyses stored in the archive (DESIGN.md 8), and what storing the
        alignment (the tau map) as well would save: analyse both takes, serialise, deserialise, analyse with the
        restored analyses (features only), align the restored analyses, compare with the fresh alignment, and the size
        a compressed tau map + confidence would take (zigzag varints of the second difference of tau in microseconds,
        confidence as 8-bit runs; the same coding as the analysis archive). */
    int cmdRestore (const Args& a)
    {
        if (a.positional.size() < 2)
            return 1;
        wav::Audio ref, tgt;
        ContextAudio beside;
        if (! readWav (a.positional[0], ref) || ! readWav (a.positional[1], tgt) || ! beside.read (a))
            return 2;
        const auto rp = pointers (ref), tp = pointers (tgt);
        const Take rt = takeOf (ref, rp), tt = takeOf (tgt, tp);
        Job job = a.job;
        job.reference = rt;
        job.target = tt;
        job.context = beside.context();
        AnalyseOptions ao;
        ao.numThreads = job.numThreads;
        const AnalyseOptions tao = targetOptions (job);
        Analysis ra, ta;
        auto t0 = Clock::now();
        if (analyse (rt, ra, nullptr, ao) != Status::ok || analyse (tt, ta, nullptr, tao) != Status::ok)
            return 4;
        const double msAnalyse = msSince (t0);
        const AlignOptions alo = AlignOptions::fromParams (a.job.params, a.job.method);
        Alignment fresh;
        t0 = Clock::now();
        if (align (ra, ta, job.offsetSeconds, fresh, nullptr, alo, job.referenceExtent) != Status::ok)
            return 4;
        const double msAlign = msSince (t0);
        t0 = Clock::now();
        const auto rb = ra.serialise(), tb = ta.serialise();
        const double msSerialise = msSince (t0);
        Analysis rr, tr, rc, tc;
        t0 = Clock::now();
        if (Analysis::deserialise (rb.data(), rb.size(), rr) != Status::ok || Analysis::deserialise (tb.data(), tb.size(), tr) != Status::ok)
            return 4;
        const double msDeserialise = msSince (t0);
        AnalyseOptions ro = ao, to = tao;
        ro.reuse = &rr;
        to.reuse = &tr;
        t0 = Clock::now();
        if (analyse (rt, rc, nullptr, ro) != Status::ok || analyse (tt, tc, nullptr, to) != Status::ok)
            return 4;
        const double msComplete = msSince (t0);
        Alignment again;
        t0 = Clock::now();
        if (align (rc, tc, job.offsetSeconds, again, nullptr, alo, job.referenceExtent) != Status::ok)
            return 4;
        const double msAlignRestored = msSince (t0);
        double maxDtau = 0.0, maxDconf = 0.0;
        size_t over01 = 0, over1 = 0;
        for (size_t k = 0; k < std::min (fresh.tau.size(), again.tau.size()); ++k)
        {
            const double d = std::abs (fresh.tau[k] - again.tau[k]);
            maxDtau = std::max (maxDtau, d);
            over01 += d > 1.0e-4 ? 1 : 0;
            over1 += d > 1.0e-3 ? 1 : 0;
            maxDconf = std::max (maxDconf, std::abs (fresh.confidence[k] - again.confidence[k]));
        }
        // the song reopened: the stored blobs deserialised and completed again, then the whole job; identical to the
        // job of the session that wrote them (the plug-in works with the archived form from the start)
        Analysis rr2, tr2, rc2, tc2;
        Alignment third;
        ro.reuse = &rr2;
        to.reuse = &tr2;
        if (Analysis::deserialise (rb.data(), rb.size(), rr2) != Status::ok || Analysis::deserialise (tb.data(), tb.size(), tr2) != Status::ok
            || analyse (rt, rc2, nullptr, ro) != Status::ok || analyse (tt, tc2, nullptr, to) != Status::ok
            || align (rc2, tc2, job.offsetSeconds, third, nullptr, alo, job.referenceExtent) != Status::ok)
            return 4;
        const bool repeatable = third.tau == again.tau && third.confidence == again.confidence
                                && rc2.serialise() == rb && tc2.serialise() == tb;
        JobResult before, after;
        job.referenceAnalysis = &rc;
        job.targetAnalysis = &tc;
        const Status sb = correct (job, before);
        job.referenceAnalysis = &rc2;
        job.targetAnalysis = &tc2;
        const Status sa = correct (job, after);
        if (sb != Status::ok || sa != Status::ok)
            return 4;
        const bool samePlan = plansEqual (before.plan, after.plan) && before.alignment.tau == again.tau
                              && after.alignment.tau == again.tau;
        const bool sameAudio = before.audio == after.audio;
        // the tau map as it would be stored: varint (zigzag) of the second difference of round (tau x 1e6) and the
        // confidence as runs of round (c x 255)
        auto varintBytes = [] (uint64_t v) { size_t n = 1; while (v >= 0x80) { v >>= 7; ++n; } return n; };
        auto zigzag = [] (int64_t v) { return (uint64_t) ((v << 1) ^ (v >> 63)); };
        size_t tauBytes = 0, confBytes = 0;
        int64_t prev = 0, prevD = 0;
        for (const double v : fresh.tau)
        {
            const auto q = (int64_t) std::floor (v * 1.0e6 + 0.5);
            const int64_t d = q - prev;
            tauBytes += varintBytes (zigzag (d - prevD));
            prev = q;
            prevD = d;
        }
        for (size_t k = 0; k < fresh.confidence.size();)
        {
            const auto q = (int) std::floor (fresh.confidence[k] * 255.0 + 0.5);
            size_t run = 1;
            while (k + run < fresh.confidence.size() && (int) std::floor (fresh.confidence[k + run] * 255.0 + 0.5) == q)
                ++run;
            confBytes += 1 + varintBytes (run);
            k += run;
        }
        std::printf ("RESULT status=ok ref_s=%.1f tgt_s=%.1f analyse_ms=%.0f align_ms=%.1f serialise_ms=%.1f deserialise_ms=%.1f "
                     "complete_ms=%.1f align_restored_ms=%.1f ref_blob=%zu tgt_blob=%zu tau_points=%zu tau_bytes=%zu "
                     "confidence_bytes=%zu max_dtau_ms=%.6f points_over_0.1ms=%zu points_over_1ms=%zu max_dconf=%.3g "
                     "restored_repeatable=%d same_plan=%d same_audio=%d plan_identity=%d\n",
                     ref.sampleRate > 0 ? (double) ref.numSamples() / ref.sampleRate : 0.0,
                     tgt.sampleRate > 0 ? (double) tgt.numSamples() / tgt.sampleRate : 0.0, msAnalyse, msAlign, msSerialise,
                     msDeserialise, msComplete, msAlignRestored, rb.size(), tb.size(), fresh.tau.size(), tauBytes, confBytes,
                     maxDtau * 1000.0, over01, over1, maxDconf, repeatable ? 1 : 0, samePlan ? 1 : 0, sameAudio ? 1 : 0,
                     before.plan.isIdentity() ? 1 : 0);
        return 0;
    }
}

int main (int argc, char* argv[])
{
    if (argc < 2)
    {
        std::printf ("usage: NazoriCli ref.wav tgt.wav out.wav [options] | correct | analyse | align | curves | cache | "
                     "cancel | invalid (see the top of tools/NazoriCli.cpp)\n");
        return 1;
    }
    const std::string cmd = argv[1];
    if (cmd == "invalid")
        return cmdInvalid();
    if (cmd == "states")
        return cmdStates();
    if (cmd == "overlap")
        return cmdOverlap();
    if (cmd == "ceiling")
        return cmdCeiling();
    if (cmd == "folds")
        return cmdFolds();
    if (cmd == "numbers")
        return cmdNumbers();
    const bool sub = cmd == "correct" || cmd == "analyse" || cmd == "align" || cmd == "curves" || cmd == "cache"
                     || cmd == "cancel" || cmd == "gaps" || cmd == "restore" || cmd == "edit" || cmd == "notes";
    const Args a = parse (argc, argv, sub ? 2 : 1);
    if (! a.ok)
        return 1;
    int r = 1;
    if (! sub || cmd == "correct")   r = cmdCorrect (a);
    else if (cmd == "edit")          r = cmdEdit (a);
    else if (cmd == "notes")         r = cmdNotes (a, a.rooms, a.brute);
    else if (cmd == "analyse")       r = cmdAnalyse (a);
    else if (cmd == "align")         r = cmdAlign (a);
    else if (cmd == "curves")        r = cmdCurves (a);
    else if (cmd == "cache")         r = cmdCache (a);
    else if (cmd == "cancel")        r = cmdCancel (a);
    else if (cmd == "gaps")          r = cmdGaps (a);
    else if (cmd == "restore")       r = cmdRestore (a);
    if (r == 1)
        std::printf ("usage: see the top of tools/NazoriCli.cpp\n");
    return r;
}
