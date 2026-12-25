// Helpers of the real engine (core/engine/*.cpp): status guard, flush-to-zero scope, content hash, the watched runner
// that keeps Progress alive while a long module call runs on a thread of its own. Not part of the API.
#pragma once

#include "../Engine.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <vector>

namespace nazori
{
struct AnalysisData;
}

namespace nazori::engine
{

/** Runs fn () -> Status, turning std::bad_alloc into outOfMemory and anything else into internalError. */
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

/** Flush-to-zero and denormals-are-zero on the calling thread for its lifetime (restored after), as
    juce::ScopedNoDenormals does for the plug-in's jobs (DESIGN.md section 8). Every engine entry point that computes
    runs inside one, so the plug-in, the CLI and every thread the engine or a module starts compute in the same mode
    (the modules' threads copy the caller's mode). x86 / x64: MXCSR FTZ | DAZ; AArch64: FPCR.FZ; elsewhere nothing. */
class ScopedFlushDenormals
{
public:
    ScopedFlushDenormals() noexcept;
    ~ScopedFlushDenormals() noexcept;
    ScopedFlushDenormals (const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator= (const ScopedFlushDenormals&) = delete;

private:
    uint64_t saved = 0;
    bool valid = false;
};

/** 64-bit hash (XXH64-style mixing) of bytes, chained through 'seed'. Deterministic on every little-endian machine. */
uint64_t hashBytes (const void* data, size_t size, uint64_t seed) noexcept;

/** analysis.event_stretch: the audio analyse () reads for a take: the take itself and, with a RenderContext, the
    recording beside it: the last whole analysisRaster () steps of context.pre and the start of context.post, at most
    kAnalysisContextSeconds of each. Points into the caller's audio (nothing is copied). */
struct Stretch
{
    const Take* take = nullptr;
    const Take *pre = nullptr, *post = nullptr;         // null: nothing is read on that side
    int64_t numPre = 0, numPost = 0;                    // samples read before / after the take (numPre: n_pre)

    /** Nothing beside the take is read: analysis.analyse_event is then analysis.analyse of the take. */
    bool alone() const noexcept { return numPre == 0 && numPost == 0; }
    int64_t numSamples() const noexcept { return numPre + take->numSamples + numPost; }

    /** One of the parts it is made of, in order: 'count' samples of 'take' from 'first' on (null: no such part). */
    struct Piece
    {
        const Take* take = nullptr;
        int64_t first = 0, count = 0;
    };
    std::array<Piece, 3> pieces() const noexcept;
};

/** The stretch of a take with this context (null: the take alone). Both are valid (checkTake, RenderContext::check). */
Stretch stretchOf (const Take& take, const RenderContext* context) noexcept;

/** The feature frames before sample numPre of a stretch, a whole number of raster steps (analysis._analyse_part). */
int64_t framesBefore (int64_t numPre, int64_t sr) noexcept;

/** analysis._analyse_part: f0, marks and marksFrac of a take cut out of its stretch's (d.wide, d.wideStart and
    d.wideFirst are set, d.numSamples and d.sr too). Allocates. */
void cutFromWide (AnalysisData& d);

/** The take's content hash: its rate, channel count, length, every sample's bits, and kAnalysisVersion. Never 0. */
uint64_t hashTake (const Take& take) noexcept;

/** Samples per piece of the whole-take passes below between two polls of 'cancelled' (2^20: ~1-3 ms of work). */
constexpr int64_t kPollSamples = int64_t (1) << 20;

/** The content hash of the analysis of a stretch, computed in pieces with 'cancelled' polled between them (0 if
    cancelled): hashTake of a take alone, else a hash of every sample of the stretch and of the take's place in it. */
uint64_t hashStretch (const Stretch& stretch, const std::function<bool()>& cancelled = {}) noexcept;

/** The stretch's mid (dsp::monoMix, numpy's order) in pieces with 'cancelled' polled between them; false if cancelled.
    The buffer is allocated without being zeroed (a zero fill of a long take is itself ~0.1 s that cannot be polled):
    every element is written by the pieces. Allocates (std::bad_alloc escapes). Non-finite samples pass into the mid
    as numpy's mean makes them (the modules read non-finite values as 0, as the Python does). */
bool midMix (const Stretch& stretch, std::unique_ptr<double[]>& out, const std::function<bool()>& cancelled);

/** Runs work (cancelFlag) on a thread of its own while the calling thread polls progress->isCancelled () (setting
    the flag the work polls) and reports Stage 'stage' from 'from' towards 'to' (an estimate growing with the elapsed
    time against expectedSeconds, never reaching 'to'), about every 10 ms. Without progress the work runs on the
    calling thread. The started thread takes over the calling thread's floating-point mode (flush-to-zero included).
    If the thread cannot be started the work runs on the calling thread. Returns what the work returned, cancelled if
    the progress asked for it (the work may finish anyway), or internalError / outOfMemory if it threw. */
Status runWatched (Progress* progress, Stage stage, double from, double to, double expectedSeconds,
                   const std::function<Status (const std::atomic<bool>& cancel)>& work) noexcept;

/** Reports (stage, f) if progress is set; returns true if the progress asks to cancel. */
bool step (Progress* progress, Stage stage, double fraction) noexcept;

} // namespace nazori::engine
