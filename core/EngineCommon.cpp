// Parts of the engine API that do not depend on the engine implementation: Params, Take, Alignment, Plan helpers,
// RenderContext, ReferenceExtent, TakeState and its refinement (pipeline.correct, Iteration 2b integration).
#include "Engine.h"
#include "dsp/Common.h"
#include "engine/AnalysisData.h"
#include "engine/EngineSupport.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace nazori
{

const char* toString (TakeState s) noexcept
{
    switch (s)
    {
        case TakeState::ok:                   return "ok";
        case TakeState::referenceMismatch:    return "reference does not match";
        case TakeState::referenceNotCovering: return "reference does not cover the target";
        case TakeState::targetSilent:         return "target is silent";
        case TakeState::targetTooShort:       return "target too short to match";
        case TakeState::midMixSilent:         return "target mid mix is silent";
        case TakeState::referenceSilent:      return "reference is silent";
        case TakeState::referenceTooNoisy:    return "reference too noisy";
    }
    return "unknown";
}

const char* RenderContext::check (const Take& target) const noexcept
{
    for (const Take* side : { &pre, &post })
    {
        if (side->numSamples < 0)
            return "context with a negative length";
        if (side->numSamples == 0 || side->numChannels == 0)
            continue;                               // empty: the source has nothing there
        if (side->channels == nullptr)
            return "context without channel pointers";
        if (side->numChannels != target.numChannels)
            return "context with another channel count than the target";
        if (! (side->sampleRate == target.sampleRate))
            return "context at another sample rate than the target";
        for (int c = 0; c < side->numChannels; ++c)
            if (side->channels[c] == nullptr)
                return "context with a null channel";
    }
    return nullptr;
}

const char* ReferenceExtent::check() const noexcept
{
    if (spans.size() > kMaxSpans)
        return "reference extent with too many spans";
    for (const auto& s : spans)
    {
        if (! std::isfinite (s.t0) || ! std::isfinite (s.t1))
            return "reference extent with a non-finite bound";
        if (s.t0 > s.t1)
            return "reference extent with a span that ends before it starts";
    }
    return nullptr;
}

bool ReferenceExtent::contains (double t) const noexcept
{
    for (const auto& s : spans)
        if (t >= s.t0 && t <= s.t1)
            return true;
    return false;
}

double ReferenceExtent::overlap (double from, double to) const noexcept
{
    try
    {
        if (! (to > from) || spans.empty())
            return 0.0;
        std::vector<TimeSpan> v;
        v.reserve (spans.size());
        for (const auto& s : spans)
        {
            const double a = std::max (from, s.t0), b = std::min (to, s.t1);
            if (b > a)
                v.push_back ({ a, b });
        }
        std::sort (v.begin(), v.end(), [] (const TimeSpan& x, const TimeSpan& y) { return x.t0 < y.t0; });
        double total = 0.0, end = -std::numeric_limits<double>::infinity();
        for (const auto& s : v)
        {
            const double a = std::max (s.t0, end);
            if (s.t1 > a)
                total += s.t1 - a;
            end = std::max (end, s.t1);
        }
        return total;
    }
    catch (...)
    {
        return 0.0;
    }
}

TakeState refineTakeState (TakeState planState, const Take& target, const Analysis& targetAnalysis) noexcept
{
    try
    {
        if (planState == TakeState::targetSilent)
        {
            // pipeline.correct: a.ndim == 2 (several channels) and np.any (np.nan_to_num (|a|) > 0); infinities
            // become large finite numbers there, so they count as sound; NaN counts as 0
            if (target.numChannels < 2 || target.numSamples <= 0 || ! target.isValid())
                return planState;
            for (int c = 0; c < target.numChannels; ++c)
            {
                const float* x = target.channels[c];
                for (int64_t i = 0; i < target.numSamples; ++i)
                    if (x[i] != 0.0f && ! std::isnan (x[i]))
                        return TakeState::midMixSilent;
            }
            return planState;
        }
        if (planState == TakeState::referenceMismatch)
        {
            // pipeline.correct: tgt_an.duration_s < MIN_MATCH_S and np.any (tgt_an.features.classes != CLS_SILENCE)
            const auto* d = targetAnalysis.data.get();
            if (d == nullptr || d->stub || ! d->hasFeatures || ! (d->durationS < kMinMatchSeconds))
                return planState;
            for (const auto c : d->features.classes)
                if (c != dsp::kClsSilence)
                    return TakeState::targetTooShort;
            return planState;
        }
    }
    catch (...) {}
    return planState;
}

TakeState refineTakeState (TakeState planState, const Take& target, const Analysis& targetAnalysis,
                           const Alignment& alignment) noexcept
{
    // pipeline.correct (Iteration 2b integration): the alignment's verdicts first, in this order
    if ((planState == TakeState::referenceMismatch || planState == TakeState::referenceNotCovering)
        && alignment.referenceSilent)
        return TakeState::referenceSilent;
    // float (noise.get ("target_sound_below_floor") or 0.0) > NOISY_BELOW_FLOOR: no noise info (None) reads as 0;
    // NaN never passes the comparison
    if (planState == TakeState::referenceMismatch && alignment.noise.present
        && alignment.noise.targetSoundBelowFloor > kNoisyBelowFloor)
        return TakeState::referenceTooNoisy;
    // then the take's own (Iteration 2a): mid mix silent, too short to match
    return refineTakeState (planState, target, targetAnalysis);
}

const char* toString (Status s) noexcept
{
    switch (s)
    {
        case Status::ok:              return "ok";
        case Status::cancelled:       return "cancelled";
        case Status::invalidArgument: return "invalidArgument";
        case Status::outOfMemory:     return "outOfMemory";
        case Status::internalError:   return "internalError";
        case Status::memoryLimit:     return "memoryLimit";
        case Status::notSupported:    return "notSupported";
    }
    return "unknown";
}

const char* toString (Stage s) noexcept
{
    switch (s)
    {
        case Stage::analyse: return "analyse";
        case Stage::align:   return "align";
        case Stage::plan:    return "plan";
        case Stage::render:  return "render";
    }
    return "unknown";
}

bool Take::isValid() const noexcept
{
    if (channels == nullptr || numChannels <= 0 || numSamples < 0 || ! (sampleRate > 0.0) || ! std::isfinite (sampleRate))
        return false;
    for (int c = 0; c < numChannels; ++c)
        if (channels[c] == nullptr && numSamples > 0)
            return false;
    return true;
}

//==============================================================================
namespace
{
    double clampOr (double v, double lo, double hi, double fallback) noexcept
    {
        if (! std::isfinite (v))
            return fallback;
        return std::min (hi, std::max (lo, v));
    }
}

Params Params::clamped() const noexcept
{
    const Params d;
    Params p = *this;
    p.timingAmount = clampOr (timingAmount, 0.0, 1.0, d.timingAmount);
    p.pitchAmount = clampOr (pitchAmount, 0.0, 1.0, d.pitchAmount);
    p.detail = clampOr (detail, 0.0, 1.0, d.detail);
    p.octave = (octave == OctaveMode::keep) ? OctaveMode::keep : OctaveMode::automatic;
    p.transpose = std::min (kMaxTranspose, std::max (-kMaxTranspose, transpose));
    p.matchMode = (matchMode == MatchMode::unisonOnly) ? MatchMode::unisonOnly : MatchMode::all;
    p.maxShiftMs = clampOr (maxShiftMs, kMinMaxShiftMs, kMaxMaxShiftMs, d.maxShiftMs);
    p.timingTolMs = clampOr (timingTolMs, 0.0, kMaxTimingTolMs, d.timingTolMs);
    p.pitchTolCents = clampOr (pitchTolCents, 0.0, kMaxPitchTolCents, d.pitchTolCents);
    p.flexibility = (flexibility == Flexibility::narrow || flexibility == Flexibility::wide) ? flexibility : Flexibility::normal;
    p.fineCents = clampOr (fineCents, -kMaxFineCents, kMaxFineCents, d.fineCents);
    p.levelAmount = clampOr (levelAmount, 0.0, 1.0, d.levelAmount);
    return p;
}

void Params::slopeLimits (double& lo, double& hi) const noexcept
{
    switch (flexibility)
    {
        case Flexibility::narrow: lo = 0.8;  hi = 1.25; return;
        case Flexibility::wide:   lo = 0.5;  hi = 2.0;  return;
        case Flexibility::normal: break;
    }
    lo = 0.67;
    hi = 1.5;
}

bool Params::operator== (const Params& o) const noexcept
{
    return timingAmount == o.timingAmount && pitchAmount == o.pitchAmount && link == o.link && detail == o.detail
        && octave == o.octave && transpose == o.transpose && matchMode == o.matchMode && maxShiftMs == o.maxShiftMs
        && timingTolMs == o.timingTolMs && pitchTolCents == o.pitchTolCents && flexibility == o.flexibility
        && protect == o.protect && fineCents == o.fineCents && levelAmount == o.levelAmount;
}

double getParam (const Params& p, ParamId id) noexcept
{
    switch (id)
    {
        case ParamId::timingAmount: return p.timingAmount;
        case ParamId::pitchAmount:  return p.pitchAmount;
        case ParamId::link:         return p.link ? 1.0 : 0.0;
        case ParamId::detail:       return p.detail;
        case ParamId::octave:       return (double) (int) p.octave;
        case ParamId::transpose:    return (double) p.transpose;
        case ParamId::matchMode:    return (double) (int) p.matchMode;
        case ParamId::maxShift:     return p.maxShiftMs;
        case ParamId::timingTol:    return p.timingTolMs;
        case ParamId::pitchTol:     return p.pitchTolCents;
        case ParamId::flexibility:  return (double) (int) p.flexibility;
        case ParamId::protect:      return p.protect ? 1.0 : 0.0;
        case ParamId::fineTune:     return p.fineCents;
        case ParamId::levelAmount:  return p.levelAmount;
    }
    return 0.0;
}

void setParam (Params& p, ParamId id, double v) noexcept
{
    if (! std::isfinite (v))
        return;
    const auto asInt = [v] (int lo, int hi) { return (int) std::lround (std::min ((double) hi, std::max ((double) lo, v))); };
    switch (id)
    {
        case ParamId::timingAmount: p.timingAmount = v; break;
        case ParamId::pitchAmount:  p.pitchAmount = v; break;
        case ParamId::link:         p.link = v >= 0.5; break;
        case ParamId::detail:       p.detail = v; break;
        case ParamId::octave:       p.octave = asInt (0, 1) == 1 ? OctaveMode::keep : OctaveMode::automatic; break;
        case ParamId::transpose:    p.transpose = asInt (-1000, 1000); break;
        case ParamId::matchMode:    p.matchMode = asInt (0, 1) == 1 ? MatchMode::unisonOnly : MatchMode::all; break;
        case ParamId::maxShift:     p.maxShiftMs = v; break;
        case ParamId::timingTol:    p.timingTolMs = v; break;
        case ParamId::pitchTol:     p.pitchTolCents = v; break;
        case ParamId::flexibility:  p.flexibility = (Flexibility) asInt (0, 2); break;
        case ParamId::protect:      p.protect = v >= 0.5; break;
        case ParamId::fineTune:     p.fineCents = v; break;
        case ParamId::levelAmount:  p.levelAmount = v; break;
    }
}

const char* paramName (ParamId id) noexcept
{
    switch (id)
    {
        case ParamId::timingAmount: return "timingAmount";
        case ParamId::pitchAmount:  return "pitchAmount";
        case ParamId::link:         return "link";
        case ParamId::detail:       return "detail";
        case ParamId::octave:       return "octave";
        case ParamId::transpose:    return "transpose";
        case ParamId::matchMode:    return "matchMode";
        case ParamId::maxShift:     return "maxShift";
        case ParamId::timingTol:    return "timingTol";
        case ParamId::pitchTol:     return "pitchTol";
        case ParamId::flexibility:  return "flexibility";
        case ParamId::protect:      return "protect";
        case ParamId::fineTune:     return "fineTune";
        case ParamId::levelAmount:  return "levelAmount";
    }
    return "unknown";
}

//==============================================================================
namespace
{
    double gridValue (const std::vector<double>& v, double step, double at, double none) noexcept
    {
        if (v.empty() || ! (step > 0.0))
            return none;
        const double pos = at / step;
        if (! (pos > 0.0))
            return v.front();
        if (pos >= (double) (v.size() - 1))
            return v.back();
        const auto i = (size_t) pos;
        const double w = pos - (double) i;
        return v[i] == v[i + 1] ? v[i] : v[i] * (1.0 - w) + v[i + 1] * w;
    }
}

double ReferenceMoves::moveAt (double tau) const noexcept { return gridValue (move, step, tau, 0.0); }
double ReferenceMoves::centsAt (double tau) const noexcept { return gridValue (cents, step, tau, 0.0); }
double ReferenceMoves::gainAt (double tau) const noexcept { return gridValue (gain, step, tau, 1.0); }

const char* ReferenceMoves::check() const noexcept
{
    if (! (step > 0.0) || ! std::isfinite (step))
        return "the reference's edits: no time step";
    if (cents.size() != move.size() || (! gain.empty() && gain.size() != move.size()))
        return "the reference's edits: arrays of different lengths";
    for (size_t j = 0; j < move.size(); ++j)
        if (! std::isfinite (move[j]) || ! std::isfinite (cents[j]) || (j > 0 && ! (move[j] - move[j - 1] > -step)))
            return "the reference's edits: a value that is not finite or a time map that runs backwards";
    for (const double g : gain)
        if (! (g >= 0.0 && g < std::numeric_limits<double>::infinity()))
            return "the reference's edits: a gain that is not finite or below 0";
    return nullptr;
}

double Plan::referenceOffsetAt (double t) const noexcept
{
    for (const auto& o : octaveShifts)
        if (t < o.t1)
            return t >= o.t0 ? referenceOffsetCents + o.cents : referenceOffsetCents;
    return referenceOffsetCents;
}

//==============================================================================
double Alignment::tauAt (double t) const noexcept
{
    if (tau.empty() || ! (step > 0.0))
        return t;
    const double pos = t / step;
    const auto last = (int64_t) tau.size() - 1;
    if (pos <= 0.0)
        return tau.front() + t;                       // slope 1 before the grid
    if (pos >= (double) last)
        return tau.back() + (t - (double) last * step);
    const auto i = (int64_t) std::floor (pos);
    const double w = pos - (double) i;
    return tau[(size_t) i] * (1.0 - w) + tau[(size_t) i + 1] * w;
}

double Alignment::confidenceAt (double t) const noexcept
{
    if (confidence.empty() || ! (step > 0.0) || ! std::isfinite (t))
        return 0.0;
    const double pos = t / step;
    const auto last = (int64_t) confidence.size() - 1;
    if (pos < 0.0 || pos > (double) last)
        return 0.0;
    const auto i = (int64_t) std::floor (pos);
    if (i >= last)
        return confidence[(size_t) last];
    const double w = pos - (double) i;
    return confidence[(size_t) i] * (1.0 - w) + confidence[(size_t) i + 1] * w;
}

const char* toString (AlignMethod m) noexcept
{
    return m == AlignMethod::soens ? "soens" : "elastic";
}

bool Plan::isIdentity() const noexcept
{
    // edit.plan_is_identity: common.Plan.is_identity (np.all (shift_cents == 0.0) and np.all (out_time == arange (N) *
    // step_s)) and no gain curve, or one that is 1 everywhere (a NaN gain is not 1), and (P2) no formant curve, or one
    // that is 0 everywhere (a NaN formant is not 0)
    for (size_t k = 0; k < shiftCents.size(); ++k)
        if (shiftCents[k] != 0.0)
            return false;
    for (size_t k = 0; k < outTime.size(); ++k)
        if (outTime[k] != (double) k * step)
            return false;
    for (const double g : gainLin)
        if (g != 1.0)
            return false;
    for (const double f : formantCents)
        if (f != 0.0)
            return false;
    return true;
}

//==============================================================================
// RenderRefs (DESIGN_edit.md 9.1 step 7)

namespace
{
    constexpr uint32_t kRefsFormat = 2;
    constexpr uint64_t kRefsSeed = 0x3153464552525A4Eull;          // "NZRREFS1"
    constexpr size_t kRefsHeader = 4 + 4 + 8 + 8 + 8 + 4 + 4;       // magic, format, targetHash, level, Hm, n, m
    constexpr int64_t kMaxWidestFrameHalf = int64_t (1) << 30;     // RenderInput::widestFrameHalfRef's range

    uint64_t bitsOf (double d) noexcept
    {
        uint64_t u = 0;
        std::memcpy (&u, &d, 8);
        return u;
    }

    void putU32 (std::vector<uint8_t>& b, uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            b.push_back ((uint8_t) (v >> (8 * i)));
    }

    void putU64 (std::vector<uint8_t>& b, uint64_t v)
    {
        for (int i = 0; i < 8; ++i)
            b.push_back ((uint8_t) (v >> (8 * i)));
    }

    uint32_t getU32 (const uint8_t* p) noexcept
    {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i)
            v |= (uint32_t) p[i] << (8 * i);
        return v;
    }

    uint64_t getU64 (const uint8_t* p) noexcept
    {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i)
            v |= (uint64_t) p[i] << (8 * i);
        return v;
    }

    /** The checksum of the archive form: engine::hashBytes over little-endian bytes. */
    uint64_t refsChecksum (const uint8_t* data, size_t size) noexcept
    {
        return engine::hashBytes (data, size, kRefsSeed);
    }
}

uint64_t RenderRefs::hash() const noexcept
{
    if (! valid)
        return 0;
    const uint64_t parts[5] = { targetHash, bitsOf (burstLevelDb), (uint64_t) widestFrameHalf, (uint64_t) bursts.size(),
                                (uint64_t) voiced.size() };
    uint64_t h = engine::hashBytes (parts, sizeof (parts), kRefsSeed);
    if (! bursts.empty())
        h = engine::hashBytes (bursts.data(), bursts.size() * sizeof (int64_t), h);
    for (const auto& v : voiced)
    {
        const uint64_t iv[2] = { bitsOf (v.first), bitsOf (v.second) };
        h = engine::hashBytes (iv, sizeof (iv), h);
    }
    return h != 0 ? h : 1;
}

bool RenderRefs::operator== (const RenderRefs& o) const noexcept
{
    return valid == o.valid && targetHash == o.targetHash && bitsOf (burstLevelDb) == bitsOf (o.burstLevelDb)
           && widestFrameHalf == o.widestFrameHalf && bursts == o.bursts && voiced == o.voiced;
}

std::vector<uint8_t> RenderRefs::serialise() const
{
    std::vector<uint8_t> b;
    if (! valid)
        return b;
    const size_t n = std::min (bursts.size(), kMaxBursts), m = std::min (voiced.size(), kMaxBursts);
    b.reserve (kRefsHeader + 8 * n + 16 * m + 8);
    for (const char c : { 'N', 'Z', 'R', 'R' })
        b.push_back ((uint8_t) c);
    putU32 (b, kRefsFormat);
    putU64 (b, targetHash);
    putU64 (b, bitsOf (burstLevelDb));
    putU64 (b, (uint64_t) widestFrameHalf);
    putU32 (b, (uint32_t) n);
    putU32 (b, (uint32_t) m);
    for (size_t i = 0; i < n; ++i)
        putU64 (b, (uint64_t) bursts[i]);
    for (size_t i = 0; i < m; ++i)
    {
        putU64 (b, bitsOf (voiced[i].first));
        putU64 (b, bitsOf (voiced[i].second));
    }
    putU64 (b, refsChecksum (b.data(), b.size()));
    return b;
}

Status RenderRefs::deserialise (const uint8_t* data, size_t size, RenderRefs& out) noexcept
{
    out = RenderRefs();
    if (size == 0)
        return Status::ok;                          // nothing stored: no references
    if (data == nullptr || size < kRefsHeader + 8 || std::memcmp (data, "NZRR", 4) != 0
        || getU32 (data + 4) != kRefsFormat)
        return Status::invalidArgument;
    const uint32_t n = getU32 (data + kRefsHeader - 8), m = getU32 (data + kRefsHeader - 4);
    if (n > kMaxBursts || m > kMaxBursts || size != kRefsHeader + 8 * (size_t) n + 16 * (size_t) m + 8
        || getU64 (data + size - 8) != refsChecksum (data, size - 8))
        return Status::invalidArgument;
    double level = 0.0;
    const uint64_t levelBits = getU64 (data + 16);
    std::memcpy (&level, &levelBits, 8);
    const auto half = (int64_t) getU64 (data + 24);
    if (std::isinf (level) || half < 0 || half > kMaxWidestFrameHalf)
        return Status::invalidArgument;             // what render () refuses as a reference
    try
    {
        RenderRefs r;
        r.valid = true;
        r.targetHash = getU64 (data + 8);
        r.burstLevelDb = level;
        r.widestFrameHalf = half;
        r.bursts.resize (n);
        for (uint32_t i = 0; i < n; ++i)
            r.bursts[i] = (int64_t) getU64 (data + kRefsHeader + 8 * (size_t) i);
        r.voiced.resize (m);
        for (uint32_t i = 0; i < m; ++i)
        {
            double iv[2];
            for (size_t k = 0; k < 2; ++k)
            {
                const uint64_t bits = getU64 (data + kRefsHeader + 8 * (size_t) n + 16 * (size_t) i + 8 * k);
                std::memcpy (&iv[k], &bits, 8);
            }
            if (! (std::isfinite (iv[0]) && std::isfinite (iv[1]) && iv[0] <= iv[1]))
                return Status::invalidArgument;
            r.voiced[i] = { iv[0], iv[1] };
        }
        out = std::move (r);
        return Status::ok;
    }
    catch (...)
    {
        out = RenderRefs();
        return Status::outOfMemory;
    }
}

//==============================================================================
void splicePatch (float* published, int64_t publishedStart, int64_t publishedLength, const RegionPatch& patch,
                  int channel) noexcept
{
    // render::splice (core/render/RenderRegion.cpp) on a float patch: the same weights, in double, rounded to float
    if (published == nullptr || publishedLength <= 0 || channel < 0 || (size_t) channel >= patch.audio.size())
        return;
    const auto& p = patch.audio[(size_t) channel];
    const auto len = (int64_t) p.size();
    if (len <= 0)
        return;
    constexpr double kPi = 3.141592653589793;       // render's kPi (math.pi)
    const int64_t fadeIn = std::min (std::max<int64_t> (patch.fadeIn, 0), len);
    const int64_t fadeOut = std::min (std::max<int64_t> (patch.fadeOut, 0), len - fadeIn);
    const int64_t a = std::max (patch.outStart, publishedStart);
    const int64_t b = std::min (patch.outStart + len, publishedStart + publishedLength);
    for (int64_t q = a; q < b; ++q)
    {
        const int64_t i = q - patch.outStart;
        double w = 1.0;
        if (i < fadeIn)
            w = 0.5 - 0.5 * std::cos (kPi * ((double) i + 0.5) / (double) fadeIn);
        else if (i >= len - fadeOut)
            w = 0.5 - 0.5 * std::cos (kPi * ((double) (len - i) - 0.5) / (double) fadeOut);
        float& o = published[q - publishedStart];
        o = w == 1.0 ? p[(size_t) i] : (float) ((1.0 - w) * (double) o + w * (double) p[(size_t) i]);
    }
}

} // namespace nazori
