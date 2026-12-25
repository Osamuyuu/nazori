// Region rendering (DESIGN_edit.md section 9): re-render only the part of a take that an edit of its plan changed,
// as a sub-take of a few seconds, and splice the result into the published render. Pure helpers on plain arrays;
// the renderer itself (Render.h) is called by the caller. docs/port_render.md section 11 says how the choices below
// were made and what tools/parity/check_region.py measured.
//
//     render::TakeRefs refs = render::TakeRefs::of (publishedInfo);     // kept with the published full render
//     render::RegionTake take;  take.take = &fullInput;  take.energy = features.energy;  take.numEnergy = n10ms;
//     take.refs = &refs;
//     render::RegionChoice rc;
//     render::regionFor (oldPlan, newPlan, take, rc);                   // changed ranges -> regions (or full render)
//     for (const render::Region& r : rc.regions)
//     {
//         render::SubTake sub;
//         render::cutSubTake (take, newPlan, r, sub);                    // the RenderInput of the sub-take
//         render::render (sub.in, patch, &info, options, run);           // the window [u(A), u(B)) of the new plan
//         for (int c = 0; c < channels; ++c)                             // 10 ms raised-cosine crossfades
//             render::splice (published[c], publishedStart, publishedLen, patch[c].data(), r);
//     }
//
// Units: plan grid indices k (input time k * stepS of the take), take samples (input), output samples of the take's
// own output axis (the published render's; output sample q is output time q / sr). A region is [A, B] of input time
// (the cut points) with the output window [u(A), u(B)) (u = Plan.out_time; old and new plans agree at the cuts).
//
// What a region render does not reproduce bit for bit (measured, docs/port_render.md 11.5): inside the window, the
// rounding of the band split's running sums (<= 3e-10 of the peak). Every position is computed on the take's own axes
// (RenderInput::TakeAxes), so grains and frames lie exactly where the full render puts them. Outside the window the
// patchwork is the full render bit for bit, except where the edit changes the full render's own take-wide widest frame
// half (render.py 'Hm'): the full render itself then moves everywhere.
#pragma once

#include "Render.h"

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace nazori::render
{

//==============================================================================
/** The plan arrays a region compares and renders: common.Plan (out_time, shift_cents on the step_s grid, edge_fade_s)
    plus the editor's optional curves (DESIGN_edit 7.6, null = absent). Non-owning. */
struct PlanArrays
{
    double stepS = dsp::kMapStepS;
    int64_t size = 0;
    const double* outTime = nullptr;
    const double* shiftCents = nullptr;
    const double* gainDb = nullptr;              // optional
    const double* formantCents = nullptr;        // optional
    double edgeFadeS = 0.0;

    /** The renderer's view of it (gainDb is the engine's post-gain, not the renderer's). */
    PlanView view() const noexcept { return { stepS, outTime, shiftCents, size, edgeFadeS, formantCents }; }
};

/** Grid indices k0 .. k1 (inclusive) of a plan. */
struct GridRange
{
    int64_t k0 = 0, k1 = 0;
};

//==============================================================================
/** How far a change of the plan at one grid point can change the render, from the options (default options in the
    comments; docs/port_render.md 11 has the measurement that checks it). Input side (seconds of input time):
    one plan step of interpolation (1 ms) + a burst island's two sides (islandReachSeconds: 175 ms each; the rigid
    stretch in front of a first mark has one side, leadReachSeconds: 203 ms) + a grain, 2 x max_period_s (44 ms) + the
    WSOLA frame and its search, 1.5 x wsola_hop_s + max (wsola_tol_s, noise_jump_s + noise_jump_search_s) (31 ms) +
    absorb_s (25 ms) + the LF band's filter, three box filters of 1 / (2 lf_split_hz) each side (60 ms; it does not carry a plan change, but a
    sub-take's bands are cut there) = 511 ms. Changes inside a voiced span reach the whole span (its synthesis-mark phase
    accumulates to its end, its end offset moves the LF layer from its middle) and WSOLA chains carry a change through a
    stretched gap: regionFor adds the spans and the chain breaks themselves, which no constant covers. */
double reachSeconds (const RenderOptions& options = RenderOptions()) noexcept;

/** How far a burst island changes the map on one side of its burst: max (island_pre_s, island_post_s) + 8 x
    island_ramp_s (rigidise's side limit). Seconds of input time. */
double islandReachSeconds (const RenderOptions& options = RenderOptions()) noexcept;

/** How far in front of a voiced span's first mark the map may leave the plan (rigidise's firsts): lead_periods periods of
    max_period_s + wsola_hop_s + 8 x island_ramp_s. Seconds of input time. */
double leadReachSeconds (const RenderOptions& options = RenderOptions()) noexcept;

/** The output-side reach (seconds of output time): what a changed frame, grain or absorb ramp touches around its own
    output position, whatever the map's slope: the N layer's frame half-width 1.5 x wsola_hop_s + a grain or a
    mark-tolerant frame, max (max_period_s, splice_hop_s) + absorb_s = 62 ms. In a compressed silence (slope 0.02)
    500 ms of input are 10 ms of output, so regionFor widens in both. */
double outputReachSeconds (const RenderOptions& options = RenderOptions()) noexcept;

/** The LF band's filter: three box filters of 2 h + 1 samples, h = floor (sr / (2 lf_split_hz)), so a sample of the
    bands depends on the input within 3 h (60 ms at the default 25 Hz). 0 when the split is off. Samples. */
int64_t bandSupportSamples (const RenderOptions& options, double sampleRate) noexcept;

//==============================================================================
/** Grid ranges where the plans differ (exact: the bits of outTime, shiftCents and, where present, gainDb /
    formantCents; a curve present in one plan only is compared with zeros, so a take's first formant or gain edit is
    a region too), merged when fewer than mergeGapS of input time lie between them. False (out empty, error set) when
    the two plans cannot be compared: another size, step or edge fade. */
bool changedRanges (const PlanArrays& oldPlan, const PlanArrays& newPlan, std::vector<GridRange>& out,
                    double mergeGapS = 0.300, std::string* error = nullptr) noexcept;

//==============================================================================
/** The choices of regionFor / cutSubTake (DESIGN_edit 9.1 step 3-4; the values the design calls "calibrate"). */
struct RegionOptions
{
    double maxRegionSeconds = 10.0;      // a region [A, B] longer than this: fullRenderNeeded
    double mergeGapSeconds = 0.300;      // changed ranges closer than this are one
    double cutMaxEnergy = 0.25;          // cut points: normalised energy (features.energy) below this
    double cutIdenticalSeconds = 0.030;  // ... where old and new plans are identical over this much input time
    double minMarginSeconds = 0.250;     // sub-take margin M = max (reach, this, the band filter's support)
    double fadeSeconds = 0.010;          // the splice's raised-cosine crossfades
    double maxGridSeconds = 0.100;       // the sub-take's cut grid: 10 ms, or the smallest common grid up to this
    double maxAlignSeconds = 1.0;        // ... aligned also to the WSOLA hop (and with alignBursts to the burst
                                         // detector's 1 ms frames) if that grid stays within this
    bool alignBursts = false;            // the sub-take start also on the burst detector's frame grid (44.1 kHz: 0.44 s
                                         // instead of 10 ms): only for sub-takes that detect their own bursts (no
                                         // TakeRefs bursts, requireRefs false); with the full render's bursts it
                                         // changed nothing (measured)
    bool breakBeforeStart = true;        // the sub-take starts before the last WSOLA chain break that precedes A
    bool breakAfterEnd = true;           // B lies after a WSOLA chain break that follows the change
    bool wholeUnits = true;              // the sub-take ends behind a voiced unit that starts less than M behind B
    bool requireRefs = true;             // no take-wide references of a full render (RegionTake::refs null or from an
                                         // identity copy): fullRenderNeeded (false: the sub-takes use their own values;
                                         // measurement only)
};

/** One region of an edit. */
struct Region
{
    int64_t kA = 0, kB = 0;              // plan grid indices of the cut points A and B
    bool atHead = false, atTail = false; // A is the take's start / B the take's end (no cut there, no crossfade)
    int64_t outStart = 0, outEnd = 0;    // the patch: output samples [u(A), u(B)), clipped to the published window
    int64_t fadeIn = 0, fadeOut = 0;     // crossfade lengths (samples) at its ends
    GridRange changed;                   // the changed grid ranges it holds (first .. last index)
    double affectedStartS = 0.0;         // the affected input extent: the changed ranges plus the voiced spans
    double affectedEndS = 0.0;           // they touch (seconds)
    // the sub-take (cutSubTake materialises it)
    int64_t s0 = 0, s1 = 0;              // its samples [s0, s1) of the take
    int64_t outShift = 0;                // output sample shift: the sub-take's output sample q is the take's q + outShift
    int64_t contextPre = -1;             // context samples before / after it: -1 = the take's own context (at the
    int64_t contextPost = -1;            // take's edges), else this many samples of the take itself
};

/** What regionFor decided. */
struct RegionChoice
{
    std::vector<Region> regions;         // sorted by A, disjoint windows
    std::vector<GridRange> changed;      // changedRanges (old, new)
    bool fullRenderNeeded = false;       // render the whole take instead (reason says why); regions is then empty
    std::string reason;
};

struct TakeRefs;

/** The take as the region helpers read it: the RenderInput of its full render (the take, rate, marks, F0 track or
    voicing frames, classes, contexts and the published window outStart / outLen; the plan in it is not read), the
    features' normalised energy (one value per 10 ms frame of the classes) and the take-wide references of the
    published full render (TakeRefs::of its RenderInfo; null = none). Non-owning. */
struct RegionTake
{
    const RenderInput* take = nullptr;
    const double* energy = nullptr;
    int64_t numEnergy = 0;
    const TakeRefs* refs = nullptr;
};

/** DESIGN_edit 9.1 step 3: the regions an edit from oldPlan (the published render's) to newPlan needs.
    1. changedRanges, merged when closer than mergeGapSeconds.
    2. Each range grows by the voiced units it touches (the voiced intervals of the published render, pitch-mark runs and
       voiced F0 runs, padded by a period: a change inside a voiced span changes it to its end and moves its LF layer from
       its middle), then by reachSeconds (input) and outputReachSeconds (output).
    3. It moves outwards to cut points: 10 ms frames of class silence or breath, normalised energy < cutMaxEnergy, outside
       every voiced unit, where both plans are identical for cutIdenticalSeconds; the nearest on each side (none before:
       the take's start; none after: its end). B also lies after a WSOLA chain break that follows the change (a voiced
       interval, or a stretch where the plan is rigid): a WSOLA chain carries a change through a stretched gap to its end.
    4. Overlapping regions merge. The sub-take of each: [A - M, B + M] (M = max (reach, minMarginSeconds, band filter)),
       started M before the last chain break that precedes A (the chain that runs into A started there; it depends on
       that voiced interval from its first mark on), ended behind a voiced unit that starts less than M behind B (what the
       renderer decides about a span, it decides about the whole of it), on the cut grid (10 ms at 44.1 / 48 / 88.2 /
       96 / 176.4 / 192 kHz; other rates the smallest common grid up to maxGridSeconds; aligned to the burst frames and
       the WSOLA hop when that stays within maxAlignSeconds); up to the take's own edge where the window reaches into the
       fade there (Plan.edge_fade_s).
    fullRenderNeeded (with the reason): the plans cannot be compared, a region is longer than maxRegionSeconds, a region
    covers the whole take, the rate has no cut grid, the plan step does not divide the 10 ms frame grid, the take has
    no classes / energy, there are no take-wide references (take.refs null or from an identity-copy render: render the
    take in full once, its RenderInfo gives them). No changed range: no region and no full render. False only for an
    invalid argument (null arrays, sample rate) or out of memory (error set). */
bool regionFor (const PlanArrays& oldPlan, const PlanArrays& newPlan, const RegionTake& take, RegionChoice& out,
                const RenderOptions& options = RenderOptions(), const RegionOptions& regionOptions = RegionOptions(),
                std::string* error = nullptr) noexcept;

//==============================================================================
/** What a sub-take render takes from the take's published full render so that it makes the full render's take-wide
    choices: its bursts (they depend on the take, never on the plan; detected again on a sub-take, frame energies and
    class lookups round differently near the thresholds), the burst detector's reference level (for a take whose full
    render found no bursts list to pass: the level keeps the threshold the full render's) and the N layer's widest
    frame half (a maximum over the whole take). regionFor also reads where that render's voiced intervals lie, with the
    marks it added past the spans' ends and across short holes (render.extend_spans: like the bursts, the take's doing,
    never the plan's). TakeRefs::of (the RenderInfo of the published full render). */
struct TakeRefs
{
    double burstLevelDb = std::numeric_limits<double>::quiet_NaN();   // RenderInfo::burstLevelDb (NaN: the sub-take's own)
    int64_t widestFrameHalf = 0;                                       // RenderInfo::widestFrameHalf (0: the sub-take's own)
    bool haveBursts = false;                                           // bursts and voiced below are the full render's
    std::vector<int64_t> bursts;                                       // RenderInfo::bursts (take samples)
    std::vector<std::pair<double, double>> voiced;                     // RenderInfo::voicedIv (take samples)

    static TakeRefs of (const RenderInfo& info)
    {
        TakeRefs r;
        r.burstLevelDb = info.burstLevelDb;
        r.widestFrameHalf = info.widestFrameHalf;
        r.haveBursts = ! info.identityPath;                            // the identity copy ran no detector
        if (r.haveBursts)
        {
            r.bursts = info.bursts;
            r.voiced = info.voicedIv;
        }
        return r;
    }
};

/** A sub-take ready for render (): 'in' points into the take's own arrays (audio, F0 track, voicing frames, classes,
    contexts) and into this object's arrays (marks, rebased plan, channel pointers). Not copyable (in points into
    it); moving keeps the pointers valid. */
struct SubTake
{
    RenderInput in;
    int64_t s0 = 0, s1 = 0;              // the take's samples it holds
    int64_t outShift = 0;                // the take's output sample q = the sub-take's q + outShift
    int64_t outStart = 0, outEnd = 0;    // the window in the take's output samples (= the region's)

    std::vector<double> marks, outTime;
    std::vector<int64_t> bursts;
    std::vector<const double*> chD, preD, postD;
    std::vector<const float*> chF, preF, postF;

    SubTake() = default;
    SubTake (SubTake&&) = default;
    SubTake& operator= (SubTake&&) = default;
    SubTake (const SubTake&) = delete;
    SubTake& operator= (const SubTake&) = delete;
};

/** DESIGN_edit 9.1 step 4: the RenderInput of a region's sub-take [s0, s1): the audio, marks, F0 frames (and voicing
    frames) and classes cut at matching frame indices, newPlan rebased (grid index k - s0 / (stepS sr); output: the
    time offset of each grid point carried over, so the output axis moves by outShift samples) and on the take's own
    axes (RenderInput::TakeAxes: every position is computed there), the contexts the
    region chose (the take's own at its edges), the take-wide references of take.refs (its bursts inside the sub-take,
    its burst level, its widest frame half; null: the sub-take's own), the window [outStart, outEnd) - outShift. The
    take must stay valid and unchanged while 'out' is used. False (error set) for a region that does not fit the take
    or plan, or out of memory. */
bool cutSubTake (const RegionTake& take, const PlanArrays& newPlan, const Region& region, SubTake& out,
                 std::string* error = nullptr) noexcept;

/** The take's burst reference level (RenderInfo::burstLevelDb) without a full render: the band split of the take (with
    its context) and the burst detector's frame energies, max (e_db). For a take whose full render took the identity
    path (no level). NaN for a take of fewer than 64 samples or 16 frames. Statuses as render (). */
RenderStatus takeBurstLevelDb (const RenderInput& take, double& levelDb, const RenderOptions& options = RenderOptions(),
                               const analysis::RunOptions& run = {}, std::string* error = nullptr) noexcept;

//==============================================================================
/** DESIGN_edit 9.1 step 5 on one channel: writes the patch (patchLen samples for output samples [patchStart,
    patchStart + patchLen)) over the published render (publishedLen samples from output sample publishedStart), with
    raised-cosine crossfades (w = 0.5 - 0.5 cos (pi (i + 0.5) / F)) over its first fadeIn and last fadeOut samples:
    published = (1 - w) published + w patch there, the patch itself between them, the published samples untouched
    outside. Samples outside the published window are skipped. */
void splice (double* published, int64_t publishedStart, int64_t publishedLen, const double* patch, int64_t patchStart,
             int64_t patchLen, int64_t fadeIn, int64_t fadeOut) noexcept;
void splice (float* published, int64_t publishedStart, int64_t publishedLen, const double* patch, int64_t patchStart,
             int64_t patchLen, int64_t fadeIn, int64_t fadeOut) noexcept;

/** The same with the region's window and fades (patch = the region's render, outEnd - outStart samples). */
inline void splice (double* published, int64_t publishedStart, int64_t publishedLen, const double* patch,
                    const Region& r) noexcept
{
    splice (published, publishedStart, publishedLen, patch, r.outStart, r.outEnd - r.outStart, r.fadeIn, r.fadeOut);
}

} // namespace nazori::render
