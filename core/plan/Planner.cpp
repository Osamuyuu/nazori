// plan.build_plan, common.validate_params and PlanConfig (see Planner.h). The step comments follow the Python's own
// section comments; every expression keeps the Python's operation order.
#include "Planner.h"
#include "PlannerParts.h"

#include "../dsp/Numeric.h"
#include "../dsp/NumberText.h"
#include "../edit/EditTypes.h"   // PlanOptions::layers: the note editor's automatic layers (additive)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace nazori::planner
{

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double kInf = std::numeric_limits<double>::infinity();
    // KEY_MAX_C: a transposition that leaves the takes further apart than this is no key difference, and a take this
    // close to the reference's own key is in that key
    constexpr double kKeyMaxC = 150.0;

    /** Frees a vector's memory (an intermediate the result and the requested debug output no longer need). */
    template <typename T>
    void release (std::vector<T>& v) noexcept
    {
        std::vector<T>().swap (v);
    }

    //==========================================================================
    // PlanConfig field table
    enum class FieldType { real, boolean, integer, lpKind };
    struct FieldDesc
    {
        const char* name;
        FieldType type;
        double PlanConfig::*real;
        bool PlanConfig::*flag;
        int64_t PlanConfig::*integer;
    };

    constexpr FieldDesc R (const char* n, double PlanConfig::*m) { return { n, FieldType::real, m, nullptr, nullptr }; }
    constexpr FieldDesc B (const char* n, bool PlanConfig::*m) { return { n, FieldType::boolean, nullptr, m, nullptr }; }
    constexpr FieldDesc I (const char* n, int64_t PlanConfig::*m) { return { n, FieldType::integer, nullptr, nullptr, m }; }

    const FieldDesc kFields[] = {
        { "lp_kind", FieldType::lpKind, nullptr, nullptr, nullptr },
        R ("lp_window_s", &PlanConfig::lpWindowS),
        R ("hold_gap_s", &PlanConfig::holdGapS),
        R ("ramp_s", &PlanConfig::rampS),
        R ("min_valid_run_s", &PlanConfig::minValidRunS),
        R ("fragment_margin_c", &PlanConfig::fragmentMarginC),
        R ("onset_hold_s", &PlanConfig::onsetHoldS),
        R ("conf_lo", &PlanConfig::confLo),
        R ("conf_hi", &PlanConfig::confHi),
        R ("gate_share", &PlanConfig::gateShare),
        R ("neighbour_fade_s", &PlanConfig::neighbourFadeS),
        B ("reweight_timing", &PlanConfig::reweightTiming),
        R ("k_trusted_conf", &PlanConfig::kTrustedConf),
        R ("phrase_merge_gap_s", &PlanConfig::phraseMergeGapS),
        R ("phrase_min_s", &PlanConfig::phraseMinS),
        R ("tol_knee", &PlanConfig::tolKnee),
        R ("limiter_knee", &PlanConfig::limiterKnee),
        B ("edge_pin", &PlanConfig::edgePin),
        R ("edge_guard_s", &PlanConfig::edgeGuardS),
        R ("edge_min_ramp_s", &PlanConfig::edgeMinRampS),
        R ("edge_min_slope", &PlanConfig::edgeMinSlope),
        R ("edge_max_slope", &PlanConfig::edgeMaxSlope),
        R ("edge_fade_s", &PlanConfig::edgeFadeS),
        R ("hold_slope", &PlanConfig::holdSlope),
        B ("octave_fold", &PlanConfig::octaveFold),
        R ("gross_gate_c", &PlanConfig::grossGateC),
        R ("gross_gate_window_s", &PlanConfig::grossGateWindowS),
        R ("octave_err_window_s", &PlanConfig::octaveErrWindowS),
        R ("octave_err_stride_s", &PlanConfig::octaveErrStrideS),
        R ("octave_err_cents", &PlanConfig::octaveErrCents),
        I ("min_k_frames", &PlanConfig::minKFrames),
        R ("k_border_c", &PlanConfig::kBorderC),
        B ("slope_clamp", &PlanConfig::slopeClamp),
        R ("monotone_min_slope", &PlanConfig::monotoneMinSlope),
        R ("snap_time_s", &PlanConfig::snapTimeS),
        R ("snap_cents", &PlanConfig::snapCents),
    };

    bool endsWith (const char* s, const char* suffix)
    {
        const size_t a = std::strlen (s), b = std::strlen (suffix);
        return a >= b && std::strcmp (s + a - b, suffix) == 0;
    }

    //==========================================================================
    // Python text of values (for the issue strings of validate_params)
    std::string pyIntText (double x)
    {
        char buf[64];
        if (std::fabs (x) < 9.0e18)
            std::snprintf (buf, sizeof buf, "%lld", (long long) x);
        else
            std::snprintf (buf, sizeof buf, "%.0f", x);
        return buf;
    }

    /** repr () of a str (no quote or backslash escaping beyond what these field values can hold). */
    std::string pyStrRepr (const std::string& s)
    {
        const bool hasSingle = s.find ('\'') != std::string::npos;
        const bool hasDouble = s.find ('"') != std::string::npos;
        const char q = (hasSingle && ! hasDouble) ? '"' : '\'';
        std::string out (1, q);
        for (unsigned char ch : s)
        {
            if (ch == '\\') out += "\\\\";
            else if (ch == (unsigned char) q) { out += '\\'; out += (char) ch; }
            else if (ch == '\n') out += "\\n";
            else if (ch == '\r') out += "\\r";
            else if (ch == '\t') out += "\\t";
            else if (ch < 0x20 || ch == 0x7f)
            {
                char buf[8];
                std::snprintf (buf, sizeof buf, "\\x%02x", ch);
                out += buf;
            }
            else out += (char) ch;
        }
        out += q;
        return out;
    }

    struct Range
    {
        const char* name;
        double lo, hi;
        bool isInt;
        double Params::*member;
    };

    // common.PARAM_RANGES, in its order
    const Range kRanges[] = {
        { "timing_amount", 0.0, 1.0, false, &Params::timingAmount },
        { "pitch_amount", 0.0, 1.0, false, &Params::pitchAmount },
        { "detail", 0.0, 1.0, false, &Params::detail },
        { "transpose_semitones", -12.0, 12.0, true, &Params::transposeSemitones },
        { "max_shift_ms", 20.0, 500.0, false, &Params::maxShiftMs },
        { "timing_tolerance_ms", 0.0, 100.0, false, &Params::timingToleranceMs },
        { "pitch_tolerance_cents", 0.0, 50.0, false, &Params::pitchToleranceCents },
        { "fine_cents", -100.0, 100.0, false, &Params::fineCents },
    };
}

//==============================================================================
std::string pythonFloatRepr (double x)
{
    if (std::isnan (x))
        return "nan";
    if (std::isinf (x))
        return x > 0 ? "inf" : "-inf";
    std::string s = dsp::shortestScientific (x);        // shortest round trip
    std::string sign;
    if (! s.empty() && s[0] == '-')
    {
        sign = "-";
        s.erase (0, 1);
    }
    const size_t ePos = s.find ('e');
    const std::string mant = s.substr (0, ePos);
    const int exp10 = std::atoi (s.c_str() + ePos + 1);
    std::string digits;
    for (char ch : mant)
        if (ch != '.')
            digits += ch;
    while (digits.size() > 1 && digits.back() == '0')
        digits.pop_back();
    const int decpt = exp10 + 1;
    std::string out;
    if (decpt <= -4 || decpt > 16)           // Python's float_repr_style 'short', mode 'r'
    {
        out = digits.substr (0, 1);
        if (digits.size() > 1)
            out += "." + digits.substr (1);
        char eb[16];
        std::snprintf (eb, sizeof eb, "e%c%02d", exp10 < 0 ? '-' : '+', std::abs (exp10));
        out += eb;
    }
    else if (decpt <= 0)
    {
        out = "0." + std::string ((size_t) -decpt, '0') + digits;
    }
    else if ((size_t) decpt >= digits.size())
    {
        out = digits + std::string ((size_t) decpt - digits.size(), '0') + ".0";
    }
    else
    {
        out = digits.substr (0, (size_t) decpt) + "." + digits.substr ((size_t) decpt);
    }
    return sign + out;
}

//==============================================================================
std::vector<std::pair<std::string, double>> PlanConfig::fields() const
{
    std::vector<std::pair<std::string, double>> v;
    for (const auto& f : kFields)
    {
        double x = 0.0;
        switch (f.type)
        {
            case FieldType::real: x = this->*f.real; break;
            case FieldType::boolean: x = (this->*f.flag) ? 1.0 : 0.0; break;
            case FieldType::integer: x = (double) (this->*f.integer); break;
            case FieldType::lpKind: x = (double) (int) lpKind; break;
        }
        v.emplace_back (f.name, x);
    }
    return v;
}

bool PlanConfig::set (const std::string& pythonName, double value, std::string* error)
{
    for (const auto& f : kFields)
    {
        if (pythonName != f.name)
            continue;
        switch (f.type)
        {
            case FieldType::real:
                this->*f.real = value;
                return true;
            case FieldType::boolean:
                if (value != 0.0 && value != 1.0)
                {
                    if (error) *error = "PlanConfig." + pythonName + ": a bool must be 0 or 1";
                    return false;
                }
                this->*f.flag = value != 0.0;
                return true;
            case FieldType::integer:
                if (! (std::fabs (value) <= 1e9) || value != std::floor (value))
                {
                    if (error) *error = "PlanConfig." + pythonName + ": not an integer within +-1e9";
                    return false;
                }
                this->*f.integer = (int64_t) value;
                return true;
            case FieldType::lpKind:
                if (value != 0.0 && value != 1.0 && value != 2.0)
                {
                    if (error) *error = "PlanConfig.lp_kind: 0 hann, 1 box, 2 level";
                    return false;
                }
                lpKind = (LpKind) (int) value;
                return true;
        }
    }
    if (error) *error = "PlanConfig has no field " + pythonName;
    return false;
}

bool PlanConfig::valid (std::string* why) const
{
    auto bad = [&] (const std::string& m) { if (why) *why = "PlanConfig: " + m; return false; };
    for (const auto& f : kFields)
    {
        if (f.type != FieldType::real)
            continue;
        const double v = this->*f.real;
        if (! std::isfinite (v))
            return bad (std::string (f.name) + " is not finite");
        if (endsWith (f.name, "_s") && ! (v >= 0.0 && v <= 1e6))
            return bad (std::string (f.name) + " outside [0, 1e6] s");
    }
    if (! (neighbourFadeS > 0.0))
        return bad ("neighbour_fade_s must be above 0");
    if (! (confLo < confHi))
        return bad ("conf_lo must be below conf_hi");
    if (! (limiterKnee >= 0.0 && limiterKnee < 1.0))
        return bad ("limiter_knee outside [0, 1)");
    if (! (minKFrames >= 0 && minKFrames <= 1000000000))
        return bad ("min_k_frames outside [0, 1e9]");
    if (! (monotoneMinSlope > 0.0 && edgeMinSlope > 0.0 && edgeMinSlope <= edgeMaxSlope))
        return bad ("slopes must be positive and edge_min_slope <= edge_max_slope");
    return true;
}

//==============================================================================
void Params::slopeLimits (double& lo, double& hi) const noexcept
{
    if (flexibility == "narrow") { lo = 0.8; hi = 1.25; return; }    // common.FLEX_LIMITS
    if (flexibility == "wide") { lo = 0.5; hi = 2.0; return; }
    lo = 0.67;
    hi = 1.5;
}

// mirrors common.validate_params
Params validateParams (const Params& p, std::vector<std::string>* issues)
{
    const Params d;
    Params out = p;
    auto note = [&] (const std::string& s) { if (issues) issues->push_back (s); };
    for (const auto& r : kRanges)
    {
        const double v = p.*(r.member);
        const double dflt = d.*(r.member);
        const bool asInt = r.isInt && p.transposeGivenAsInt;
        // {v!r}: an int prints as an int, a float as Python's repr
        const std::string vText = (asInt && std::isfinite (v) && v == std::floor (v)) ? pyIntText (v) : pythonFloatRepr (v);
        const std::string dText = r.isInt ? pyIntText (dflt) : pythonFloatRepr (dflt);
        double x = v;
        if (std::isnan (x))
        {
            note (std::string (r.name) + "=NaN -> default " + dText);
            x = dflt;
        }
        if (r.isInt && x == x && std::fabs (x) != kInf)
        {
            const double xi = std::floor (x + 0.5);
            if (xi != x)
                note (std::string (r.name) + "=" + vText + " rounded to " + pyIntText (xi));
            x = xi;
        }
        if (x < r.lo || x > r.hi)
        {
            const double y = x < r.lo ? r.lo : r.hi;
            const std::string lo = r.isInt ? pyIntText (r.lo) : pythonFloatRepr (r.lo);
            const std::string hi = r.isInt ? pyIntText (r.hi) : pythonFloatRepr (r.hi);
            const std::string yText = r.isInt ? pyIntText (y) : pythonFloatRepr (y);
            note (std::string (r.name) + "=" + vText + " outside [" + lo + ", " + hi + "] -> " + yText);
            x = y;
        }
        out.*(r.member) = x;
    }
    out.transposeGivenAsInt = true;
    if (p.flexibility != "narrow" && p.flexibility != "normal" && p.flexibility != "wide")
    {
        note ("flexibility=" + pyStrRepr (p.flexibility) + " unknown -> 'normal'");
        out.flexibility = "normal";
    }
    return out;
}

const char* toString (PlanState s) noexcept
{
    switch (s)
    {
        case PlanState::ok: return "ok";
        case PlanState::referenceMismatch: return "reference does not match";
        case PlanState::referenceNotCovering: return "reference does not cover the target";
        case PlanState::targetSilent: return "target is silent";
    }
    return "ok";
}

bool PlanResult::isIdentity() const noexcept
{
    for (double s : shiftCents)
        if (! (s == 0.0))
            return false;
    for (size_t k = 0; k < outTime.size(); ++k)
        if (! (outTime[k] == (double) k * stepS))   // np.arange (len (out_time)) * step_s
            return false;
    return true;
}

//==============================================================================
// mirrors plan.build_plan
bool buildPlan (const TakeInput& ref, const TakeInput& tgt, const AlignmentInput& al, const Params& params,
                double tgtOffsetInRefS, const PlanConfig& cfg, const std::vector<OctaveSpan>* refOctave,
                const std::vector<OctaveSpan>* tgtOctave, PlanResult& out, std::string* error,
                const PlanOptions& options, const std::atomic<bool>* cancel)
{
    using namespace detail;
    out = PlanResult();
    auto fail = [&] (const std::string& m)
    {
        if (error) *error = "plan: " + m;
        out = PlanResult();
        return false;
    };
    auto cancelled = [&] { return cancel != nullptr && cancel->load (std::memory_order_relaxed); };

    // ------------------------------------------------------------------ arguments
    std::string why;
    if (! cfg.valid (&why))
        return fail (why);
    for (const TakeInput* tk : { &ref, &tgt })
    {
        if (tk->f0.f0Cents == nullptr && tk->f0.size > 0)
            return fail ("an F0 track is missing");
        if (! (std::isfinite (tk->f0.hopS) && tk->f0.hopS > 0.0 && std::isfinite (1.0 / tk->f0.hopS)))
            return fail ("an F0 hop is not finite and positive (or so short that 1 s holds infinitely many frames)");
    }
    if (tgt.numFrames > 0 && tgt.classes == nullptr)
        return fail ("target frame classes missing");
    if (! (std::isfinite (tgt.featureHopS) && iround (tgt.featureHopS / dsp::kMapStepS) >= 1
           && tgt.featureHopS <= 1e3))
        return fail ("target feature hop must be finite and at least half a grid step");

    std::vector<std::string> issues;
    const Params P = validateParams (params, &issues);
    const double step = al.stepS;
    if (! (std::fabs (step - dsp::kMapStepS) <= 1e-15))
        return fail ("alignment.step_s != MAP_STEP_S");
    const size_t N = al.size;
    if (N < 1 || al.tau == nullptr)
        return fail ("alignment.tau is empty");
    for (size_t k = 0; k < N; ++k)
        if (! std::isfinite (al.tau[k]))
            return fail ("alignment.tau is not finite");
    if (al.confidence == nullptr || al.confidenceSize != N)
        return fail ("alignment.confidence and tau differ in length");
    // fold_octave_spans raises (math.log2 (0.0): ValueError) for a span with a period so long that 1 / (P * 440) is 0,
    // when the folds run at all (octave_fold, some span known); NaN / inf fields otherwise fold nothing, as there
    const bool foldsRun = cfg.octaveFold && ((refOctave != nullptr && ! refOctave->empty())
                                             || (tgtOctave != nullptr && ! tgtOctave->empty()));
    for (const auto* sp : { refOctave, tgtOctave })
        if (foldsRun && sp != nullptr)
            for (const auto& s : *sp)
                if (s.periodS > 0.0 && s.foldCents != 0.0 && ! (1.0 / (s.periodS * 440.0) > 0.0))
                    return fail ("an octave span's period is too long (math.log2 (0): the Python raises)");

    std::vector<double> conf (N), t (N), tau (al.tau, al.tau + N);
    for (size_t k = 0; k < N; ++k)
    {
        conf[k] = nanToNum (al.confidence[k]);
        t[k] = (double) k * step;                         // np.arange (N, dtype=float64) * step
    }
    const double sT = P.timingAmount, sP = P.pitchAmount, D = P.detail;
    const double offset = tgtOffsetInRefS;
    PlanDebug& dbg = out.debug;
    dbg.paramsUsed = P;
    dbg.paramIssues = issues;
    dbg.offsetS = offset;
    const int8_t* classes = tgt.classes;
    const size_t nFrames = tgt.numFrames;
    const double fhop = tgt.featureHopS;
    if (cancelled())
        return fail ("cancelled");

    // ------------------------------------------------------------------ confidence weight, take-level gate
    const double refDur = ref.durationS > 0.0 ? ref.durationS
                        : (ref.sampleRate != 0.0 ? (double) ref.numSamples / ref.sampleRate : 0.0);
    double extLo = -offset, extHi = refDur - offset;
    // ref_events: Python's min () of the starts and max () of the ends
    const bool useSpans = ! options.refExtent.empty();
    for (size_t i = 0; i < options.refExtent.size(); ++i)
    {
        const ExtentSpan& s = options.refExtent[i];
        extLo = i == 0 ? s.t0 : pyMin (extLo, s.t0);
        extHi = i == 0 ? s.t1 : pyMax (extHi, s.t1);
    }
    const ExtentUnion extentUnion = useSpans ? ExtentUnion::make (options.refExtent) : ExtentUnion();
    std::vector<double> Wg;
    std::vector<PlanPhrase> phr;
    double share = 0.0;
    int64_t nSound = 0, nCov = 0;
    timingWeights (conf, classes, nFrames, fhop, cfg, true, extLo, extHi, step, Wg, phr, share, nSound, nCov,
                   useSpans ? &extentUnion : nullptr);
    PlanState state;
    if (nSound == 0)
        state = PlanState::targetSilent;
    else if (nCov == 0)
        state = PlanState::referenceNotCovering;
    else if (share < cfg.gateShare || al.referenceSilent)
        state = PlanState::referenceMismatch;
    else
        state = PlanState::ok;
    const bool gated = state != PlanState::ok;
    dbg.state = state;
    dbg.matchedShare = share;
    if (nCov > 0)
    {
        double sure = 0.0;
        for (const auto& p : phr)
            sure += confWeight (p.conf, 0.4, 0.7) * (double) p.coveredFrames;
        dbg.agreement = sure / (double) nCov;
    }
    dbg.coveredShare = nSound ? (double) nCov / (double) nSound : 0.0;
    dbg.nSoundFrames = nSound;
    dbg.nCoveredFrames = nCov;
    dbg.refExtentLo = extLo;
    dbg.refExtentHi = extHi;
    dbg.nRefExtentSpans = (int64_t) extentUnion.size();
    dbg.phrases = phr;

    // ------------------------------------------------------------------ timing
    std::vector<double> d (N);
    for (size_t k = 0; k < N; ++k)
        d[k] = tau[k] - offset - t[k];                    // tau - offset - t
    std::vector<double> dW, dRig;
    int64_t nFlat = 0;
    if (gated)
    {
        dW.assign (N, 0.0);
        dRig.assign (N, 0.0);
    }
    else if (! cfg.reweightTiming)
    {
        dW = d;
        dRig = d;
    }
    else
    {
        weightedDisplacement (d, Wg, step, cfg.monotoneMinSlope, phr, cfg.neighbourFadeS, dW, dRig, nFlat);
    }
    std::vector<double> dTol (N), g (N);
    deadzoneKnee (dW.data(), N, P.timingToleranceMs * 1e-3, cfg.tolKnee, dTol.data());
    softLimit (dTol.data(), N, P.maxShiftMs * 1e-3, cfg.limiterKnee, g.data());
    int64_t limited = 0;                                 // limited_points (g and d_tol do not change below)
    for (size_t k = 0; k < N; ++k)
        if (std::fabs (g[k] - dTol[k]) > 1e-4)
            ++limited;
    release (dTol);
    const bool keep = options.debugArrays;
    if (! keep)
    {
        release (d);
        release (dW);
        release (dRig);
        release (Wg);
    }
    // the reference's own edits in time: where the reference moved, the target goes with it (RefEditInput)
    const double* const refMove = gated ? nullptr : options.refEdit.moveS;
    const double* const refShift = options.refEdit.shiftCents;
    if (refMove != nullptr)
        for (size_t k = 0; k < N; ++k)
            g[k] += refMove[k];
    std::string rsrc;
    Mask rigid;
    if (P.protect)
    {
        rigid = gridRigid (al, tgt, N, rsrc);
    }
    else
    {
        rigid.assign (N, 0);
        rsrc = "protect off";
    }
    // edge pins, slope clamp and held edges act on the FULL-strength displacement; s_T scales the result
    std::vector<double> gFull (N);
    bool anyNonZero = false;
    for (size_t k = 0; k < N; ++k)
    {
        gFull[k] = std::fabs (g[k]) < cfg.snapTimeS ? 0.0 : g[k];
        anyNonZero = anyNonZero || gFull[k] != 0.0;
    }
    std::shared_ptr<edit::AutomaticLayers> layers;
    if (options.layers)
    {
        if (nFrames == 0 && N > 1)
            return fail ("PlanOptions::layers needs the target's frame classes (edit._step_class: IndexError)");
        if (tgt.energy == nullptr && nFrames > 0)
            return fail ("PlanOptions::layers needs TakeInput::energy");
        layers = std::make_shared<edit::AutomaticLayers>();
    }
    const bool moved = sT != 0.0 && anyNonZero;
    std::vector<double> loB, hiB;
    if (moved || layers)
    {
        double vLo, vHi;
        P.slopeLimits (vLo, vHi);
        slopeBounds (tau.data(), N, rigid, classes, nFrames, fhop, step, vLo, vHi, cfg.monotoneMinSlope,
                     cfg.edgeMaxSlope, loB, hiB);
        if (refMove != nullptr)                          // a stretch the reference was given is one the target may take
            for (size_t k = 0; k < loB.size(); ++k)
            {
                const double sTau = (tau[k + 1] - tau[k]) / step;
                if (rigid[k] && std::fabs (sTau - 1.0) <= 1e-9)
                    continue;                            // consonants keep their length
                const double s = sTau + (refMove[k + 1] - refMove[k]) / step;
                loB[k] = pyMax (cfg.monotoneMinSlope, pyMin (loB[k], s));
                hiB[k] = pyMin (cfg.edgeMaxSlope, pyMax (hiB[k], s));
            }
    }
    FullDisplacement full;
    if (moved && ! fullDisplacement (gFull, t, loB, hiB, classes, nFrames, fhop, step, cfg, options.holdHead,
                                     options.holdTail, full))
        return fail ("pin_edges on a single grid point (the Python raises IndexError)");
    if (layers)
    {
        // edit._unit_g_full: the same displacement whatever s_T is
        edit::AutomaticLayers& L = *layers;
        L.gFull = gFull;
        FullDisplacement unit = full;
        if (anyNonZero && ! moved
            && ! fullDisplacement (L.gFull, t, loB, hiB, classes, nFrames, fhop, step, cfg, options.holdHead,
                                   options.holdTail, unit))
            return fail ("PlanOptions::layers: pin_edges on a single grid point (edit.automatic_layers raises "
                         "IndexError)");
        L.lo = std::move (loB);
        L.hi = std::move (hiB);
        L.edgesPresent = anyNonZero;
        L.edgeHead = unit.head;                          // pin_edges' report, before s_T
        L.edgeTail = unit.tail;
    }
    if (cancelled())
        return fail ("cancelled");
    std::vector<double> outTime (N);
    for (size_t k = 0; k < N; ++k)
    {
        double disp = sT * gFull[k];
        disp = std::fabs (disp) < cfg.snapTimeS ? 0.0 : disp;
        outTime[k] = t[k] + disp;
    }
    int64_t nRep = 0;
    if (sT != 0.0)
        nRep = monotoneRepair (outTime, step, cfg.monotoneMinSlope);
    for (size_t k = 0; k + 1 < N; ++k)
        if (! (outTime[k + 1] - outTime[k] > 0.0))
            return fail ("out_time not strictly increasing after the repair");
    EdgeReport head = full.head, tail = full.tail;
    if (moved)                                           // the edge report describes the final map (s_T, clamp)
    {
        const double dvH = outTime[0];
        const double dvT = outTime[N - 1] - t[N - 1];
        head.heldS = sT * full.heldHead;
        head.dispAfterMs = dvH * 1e3;
        head.gapS = pyMax (0.0, dvH);
        head.lostS = pyMax (0.0, -dvH);
        tail.heldS = sT * full.heldTail;
        tail.dispAfterMs = dvT * 1e3;
        tail.gapS = pyMax (0.0, -dvT);
        tail.lostS = pyMax (0.0, dvT);
    }
    if (! keep)
    {
        release (g);
        release (gFull);
    }
    dbg.nMonotoneRepairs = nRep;
    dbg.nSlopeClamped = full.nClamp;
    dbg.nWeightFlattened = nFlat;
    dbg.limitedPoints = limited;
    dbg.holdHead = options.holdHead;
    dbg.holdTail = options.holdTail;
    dbg.edgesPresent = moved;
    dbg.head = head;
    dbg.tail = tail;

    // ------------------------------------------------------------------ pitch (both layers at unit strength)
    // a harmony voice: which points follow a pitch of their own (HarmonyFollow)
    HarmonyFollow harmony;
    if (options.harmony)
    {
        std::vector<double> with (N);
        Mask matched (N, 0);
        if (! gated)
            for (const auto& p : phr)
                if (p.conf >= 0.5)
                    std::fill (matched.begin() + p.g0, matched.begin() + p.g1, (uint8_t) 1);
        for (size_t k = 0; k < N; ++k)
            with[k] = matched[k] ? tau[k] : outTime[k] + offset - (refMove != nullptr ? refMove[k] : 0.0);
        options.harmony ({ with, matched, gated }, harmony);
        if (cancelled())
            return fail ("cancelled");
        if (harmony.governs.size() != N || harmony.follow.size() != N)
            harmony = {};
    }
    const bool haveHarmony = ! harmony.governs.empty();
    const auto governed = [&] (size_t k) { return haveHarmony && harmony.governs[k] != 0; };
    std::vector<double> c (N), r0 (N), wp (N);
    Mask both (N), trusted (N), alone (haveHarmony ? N : 0, 0);
    for (size_t k = 0; k < N; ++k)
    {
        c[k] = centsAt (tgt.f0, t[k]);
        r0[k] = centsAt (ref.f0, tau[k]);
        wp[k] = confWeight (al.pitchConfidence != nullptr ? al.pitchConfidence[k] : conf[k], cfg.confLo, cfg.confHi);
        both[k] = (std::isfinite (c[k]) && std::isfinite (r0[k]) && wp[k] > 0.0) ? 1 : 0;
        if (haveHarmony && (gated || governed (k)))      // compared with the reference below, or not at all
            both[k] = 0;
    }
    for (int side = 0; side < 2; ++side)                 // an isolated fragment is no note: not where a take has only one
    {
        const F0Input& f0 = side == 0 ? tgt.f0 : ref.f0;
        const std::vector<double>& at = side == 0 ? t : tau;
        std::vector<double> kept;
        if (! dropIsolated (f0, kept))
            continue;
        F0Input notes = f0;
        notes.f0Cents = kept.data();
        for (size_t k = 0; k < N; ++k)
            if (both[k] && ! std::isfinite (centsAt (notes, at[k])))
                both[k] = 0;
        if (haveHarmony && side == 0)
            for (size_t k = 0; k < N; ++k)
                alone[k] = std::isfinite (c[k]) && ! std::isfinite (centsAt (notes, at[k])) ? 1 : 0;
    }
    int64_t nTrusted = 0, nBoth = 0;
    for (size_t k = 0; k < N; ++k)
    {
        trusted[k] = (both[k] && conf[k] >= cfg.kTrustedConf) ? 1 : 0;
        nTrusted += trusted[k];
        nBoth += both[k];
    }
    // the interval between the takes: iv, the median of c - r0 over the trusted points, or over all when too few are
    const bool fromTrusted = nTrusted >= std::max<int64_t> (cfg.minKFrames, 1);
    const Mask& judged = fromTrusted ? trusted : both;
    const int64_t nIv = fromTrusted ? nTrusted : nBoth;
    double iv = 0.0;
    if (nIv > 0)
    {
        std::vector<double> diff;
        diff.reserve ((size_t) nIv);
        for (size_t k = 0; k < N; ++k)
            if (judged[k])
                diff.push_back (c[k] - r0[k]);
        iv = dsp::npMedianInPlace (diff.data(), diff.size());             // float (np.median (...))
        if (P.octaveAuto && ! std::isfinite (iv))
            return fail ("the median of target - reference is not finite (the Python raises in math.floor)");
    }
    double kOct;
    std::string kSrc;
    if (! P.octaveAuto)
    {
        kOct = 0.0;
        kSrc = "octave off (K = transpose only)";
    }
    else if (nIv > 0)
    {
        kOct = octaveOffset (iv, cfg.kBorderC);
        char buf[200];
        std::snprintf (buf, sizeof buf, "median of target - reference over %lld %s grid points (%.1f cents)",
                       (long long) nIv, fromTrusted ? "trusted" : "weighted", iv);
        kSrc = buf;
    }
    else
    {
        kOct = al.octaveOffsetCents;
        kSrc = "alignment.octave_offset_cents (nothing to compare)";
    }
    // the transposition is part of the reference where it explains the distance between the takes (another key, in the
    // octave nearest to the take); otherwise the takes are compared without it and it comes on top of the correction
    const double tr = P.transposeSemitones * 100.0;      // float (transpose) * 100.0
    double onTop = tr;
    if (nIv > 0 && ! haveHarmony)                        // (a harmony is no other key)
    {
        const double kKey = P.octaveAuto ? 1200.0 * std::floor ((iv - tr) / 1200.0 + 0.5) : 0.0;
        const double own = std::fabs (iv - kOct);        // distance to the reference's own key
        if (std::fabs (iv - kKey - tr) < pyMin (own, kKeyMaxC) && (kKey == kOct || own > kKeyMaxC))
        {
            kOct = kKey;
            onTop = 0.0;
        }
    }
    const double kKeyed = kOct + tr;
    const double Km = kKeyed - onTop;                    // r - c is measured with this offset
    // the fine tuning says nothing about the takes: always on top (0: every value as without it, bit for bit)
    const double K = kKeyed + P.fineCents;
    onTop = onTop + P.fineCents;
    // octave folds: K stays the one of the unfolded tracks; at each grid point the candidate folds are applied only in
    // the combination that brings r - c closest to 0
    int64_t nFoldT = 0, nFoldR = 0;
    Mask useT (N, 0), useR (N, 0);
    const bool haveT = tgtOctave != nullptr && ! tgtOctave->empty();
    const bool haveR = refOctave != nullptr && ! refOctave->empty();
    const bool foldable = cfg.octaveFold && (haveT || haveR);
    std::vector<double> cc, rc;
    if (foldable)
    {
        const std::vector<OctaveSpan> kNone;
        cc = c;
        rc = r0;
        foldOctaveSpans (cc, t, haveT ? *tgtOctave : kNone);
        foldOctaveSpans (rc, tau, haveR ? *refOctave : kNone);
    }
    // the octave stretch by stretch: the reference is compared an octave lower / higher there, like with another K
    std::vector<OctaveStretch>& stretches = out.octaveStretches;
    if (options.octavePerStretch && P.octaveAuto && ! gated)
    {
        std::vector<double> foldT, foldR;
        if (foldable)
        {
            foldT.resize (N);
            foldR.resize (N);
            for (size_t k = 0; k < N; ++k)
            {
                foldT[k] = std::isfinite (c[k]) ? cc[k] - c[k] : 0.0;
                foldR[k] = std::isfinite (r0[k]) ? rc[k] - r0[k] : 0.0;
            }
        }
        stretches = octaveStretches (c, r0, Km, foldT, foldR, both, step);
        for (const auto& o : stretches)
            for (int64_t k = o.g0; k < o.g1; ++k)
            {
                r0[(size_t) k] = r0[(size_t) k] + o.cents;
                if (foldable)
                    rc[(size_t) k] = rc[(size_t) k] + o.cents;
            }
    }
    {
        size_t q = 0;
        int64_t nBelow = 0, nSame = 0, nAbove = 0;
        for (size_t k = 0; k < N; ++k)
        {
            while (q < stretches.size() && (int64_t) k >= stretches[q].g1)
                ++q;
            if (! both[k])
                continue;
            const double o = kOct + (q < stretches.size() && (int64_t) k >= stretches[q].g0 ? stretches[q].cents : 0.0);
            ++(o < -600.0 ? nBelow : o > 600.0 ? nAbove : nSame);
        }
        dbg.octaveBelowS = (double) nBelow * step;
        dbg.octaveSameS = (double) nSame * step;
        dbg.octaveAboveS = (double) nAbove * step;
    }
    if (haveHarmony)                                     // what a harmony voice follows takes the reference's place
        for (size_t k = 0; k < N; ++k)
        {
            if (! governed (k))
                continue;
            r0[k] = harmony.follow[k] - Km;
            if (foldable)
                rc[k] = r0[k];
            wp[k] = 1.0;
            both[k] = std::isfinite (c[k]) && std::isfinite (r0[k]) && ! alone[k] ? 1 : 0;
        }
    const bool pitchOnly = gated && std::any_of (both.begin(), both.end(), [] (uint8_t v) { return v != 0; }) && haveHarmony;
    if (foldable)
    {
        std::vector<double> changeT (N), changeR (N);
        for (size_t k = 0; k < N; ++k)
        {
            const double ft = std::isfinite (c[k]) ? cc[k] - c[k] : 0.0;     // candidate change of c
            const double fr = std::isfinite (r0[k]) ? rc[k] - r0[k] : 0.0;
            changeT[k] = ft;
            changeR[k] = fr;
            const double e0 = both[k] ? r0[k] + Km - c[k] : 0.0;
            const double opts[4] = { e0, e0 - ft, e0 + fr, e0 - ft + fr };    // none, target, reference, both
            const bool has[4] = { true, ft != 0.0, fr != 0.0, ft != 0.0 && fr != 0.0 };
            const double nfold[4] = { 0.0, 1.0, 1.0, 2.0 };
            double score[4];
            for (int o = 0; o < 4; ++o)
                score[o] = (has[o] ? std::fabs (opts[o]) : kInf) - 1e-9 * nfold[o];
            const size_t ch = dsp::npArgmin (score, 4);   // ties: the first (the more folds win by the 1e-9 bias)
            useT[k] = (both[k] && (ch == 1 || ch == 3)) ? 1 : 0;
            useR[k] = (both[k] && (ch == 2 || ch == 3)) ? 1 : 0;
        }
        for (size_t k = 0; k < N; ++k)
        {
            if (useT[k])
            {
                c[k] = cc[k];
                ++nFoldT;
            }
            if (useR[k])
            {
                r0[k] = rc[k];
                ++nFoldR;
            }
        }
        out.targetFolds = foldStretches (changeT, useT, both);
        out.referenceFolds = foldStretches (changeR, useR, both);
    }
    release (cc);
    release (rc);
    std::vector<double> r (N), e (N), rRef;
    if (keep || layers)
        rRef.resize (N);
    for (size_t k = 0; k < N; ++k)
    {
        r[k] = r0[k] + Km;
        e[k] = both[k] ? r[k] - c[k] : 0.0;
        if (! rRef.empty())
            rRef[k] = r0[k] + K;                         // debug['r_ref']: with a transposition on top, too
    }
    release (r0);
    // the reference's own edits in pitch: rSung and rEdit are what it sang and what it sings now; r (and e) become the one
    // nearer to the target, by which the steps below decide what is an octave error or another line
    std::vector<double> rSung, rEdit;
    if (refShift != nullptr)
    {
        rSung = r;
        rEdit.resize (N);
        for (size_t k = 0; k < N; ++k)
        {
            if (governed (k))                            // (in what it follows already)
            {
                rEdit[k] = r[k];
                continue;
            }
            rEdit[k] = r[k] + refShift[k];
            if (! rRef.empty())
                rRef[k] = rRef[k] + refShift[k];
            if (both[k] && std::fabs (rEdit[k] - c[k]) < std::fabs (e[k]))
            {
                r[k] = rEdit[k];
                e[k] = r[k] - c[k];
            }
        }
    }
    if (cancelled())
        return fail ("cancelled");
    Mask octErr = octaveErrFlags (e, both, iround (cfg.octaveErrWindowS / step),
                                  std::max<int64_t> (1, iround (cfg.octaveErrStrideS / step)), cfg.octaveErrCents);
    // int (math.ceil (hop / step - 1e-9)), evaluated where a guard has flags to grow (as the Python does). An F0 hop
    // of 2^63 grid steps or more (about 9.2e15 s) cannot be grown: math.ceil (inf) raises OverflowError, and an index
    // beyond int64 makes np.add.at raise IndexError. Below that the growth is numpy's int64 arithmetic (growMask).
    const double gwF = std::ceil (tgt.f0.hopS / step - 1e-9);
    const bool gwUsable = gwF < 9223372036854775808.0;                     // false for inf (and NaN)
    const int64_t gw = gwUsable ? (int64_t) gwF : 0;
    const char* const gwRefusal = "the target F0 hop is too long to grow a guard by (2^63 grid steps or more: the "
                                  "Python raises OverflowError / IndexError)";
    const auto any = [] (const Mask& m) { return std::any_of (m.begin(), m.end(), [] (uint8_t v) { return v != 0; }); };
    if (any (octErr))
    {
        if (! gwUsable)
            return fail (gwRefusal);
        octErr = growMask (octErr, gw, both);
    }
    Mask valid0 (N);
    for (size_t k = 0; k < N; ++k)
        valid0[k] = (both[k] && ! octErr[k]) ? 1 : 0;
    // gross differences out of the smoother's runs (integration 2a)
    int64_t nGross = 0;
    Mask gross (N, 0);
    std::vector<double> em;
    if (cfg.grossGateC >= 0.0 && any (valid0))
    {
        std::vector<double> ev (N);
        for (size_t k = 0; k < N; ++k)
            ev[k] = valid0[k] ? e[k] : 0.0;
        em = medianPerRun (ev.data(), valid0, nWindow (cfg.grossGateWindowS, dsp::kMapStepS));
        for (size_t k = 0; k < N; ++k)
            gross[k] = (valid0[k] && std::fabs (em[k]) > cfg.grossGateC) ? 1 : 0;
        if (any (gross))
        {
            if (! gwUsable)
                return fail (gwRefusal);
            gross = growMask (gross, gw, valid0);
        }
        for (size_t k = 0; k < N; ++k)
        {
            nGross += gross[k];
            if (gross[k])
                valid0[k] = 0;
        }
    }
    if (! keep)
        release (em);
    Mask voicedT (N), rejected (N);
    for (size_t k = 0; k < N; ++k)
    {
        voicedT[k] = std::isfinite (c[k]) ? 1 : 0;
        rejected[k] = (both[k] && ! valid0[k]) ? 1 : 0;
    }
    const int64_t nShort = iround (cfg.minValidRunS / step);
    const Mask valid1 = dropShortRuns (valid0, nShort, &voicedT);
    const Mask validRest = dropRejectedRests (valid1, rejected, voicedT, nShort);
    Mask valid = validRest;
    if (cancelled())
        return fail ("cancelled");
    const double maxPs = P.maxPitchShiftCents();
    std::vector<double> ds;
    Mask far;
    slowDifference (r, c, valid, voicedT, maxPs, cfg, ds, far);
    if (cancelled())
        return fail ("cancelled");
    int64_t nFrag = 0;
    if (cfg.fragmentMarginC >= 0.0 && any (valid))
    {
        Mask validF = dropInconsistentFragments (valid, voicedT, ds, c, cfg.fragmentMarginC, nFrag);
        if (nFrag)
        {
            valid = std::move (validF);
            slowDifference (r, c, valid, voicedT, maxPs, cfg, ds, far);
        }
    }
    release (r);
    Mask ok (N);
    int64_t nIntent = 0, nOk = 0;
    for (size_t k = 0; k < N; ++k)
    {
        ok[k] = (valid[k] && ! far[k]) ? 1 : 0;
        nIntent += valid[k] && far[k] ? 1 : 0;
        nOk += ok[k];
    }
    std::vector<double> slow (N, 0.0), fast (N, 0.0);
    Mask other (N, 0), on (N, 0);
    int64_t nHold = 0;
    if (! gated || pitchOnly)
    {
        std::vector<double> x (N), dsEdit;
        if (refShift != nullptr)                         // ds: of what the reference sang; dsEdit: of what it sings now
        {
            Mask unused;
            slowDifference (rEdit, c, valid, voicedT, maxPs, cfg, dsEdit, unused);
            slowDifference (rSung, c, valid, voicedT, maxPs, cfg, ds, unused);
            for (size_t k = 0; k < N; ++k)
                e[k] = both[k] ? rEdit[k] - c[k] : 0.0;
        }
        for (size_t k = 0; k < N; ++k)
            x[k] = ok[k] ? ds[k] : 0.0;
        deadzoneKnee (x.data(), N, P.pitchToleranceCents, cfg.tolKnee, x.data());
        if (refShift != nullptr)
            for (size_t k = 0; k < N; ++k)
                if (ok[k])
                {
                    x[k] = x[k] + (dsEdit[k] - ds[k]);
                    ds[k] = dsEdit[k];
                }
        for (size_t k = 0; k < N; ++k)
            x[k] = wp[k] * x[k];
        other = otherNotes (ok, far, voicedT, step);
        Mask hold (N);
        for (size_t k = 0; k < N; ++k)
            hold[k] = (voicedT[k] && ! other[k]) ? 1 : 0;
        slow = holdVoiced (x, ok, hold, cfg.holdGapS, step, on);
        slow = fillGaps (slow, on, cfg.holdGapS, cfg.rampS, step);
        for (size_t k = 0; k < N; ++k)
            x[k] = ok[k] && ! (haveHarmony && harmony.governs[k] == 2) ? wp[k] * (e[k] - ds[k]) : 0.0;
        fast = fillGaps (x, ok, cfg.holdGapS, cfg.rampS, step);
        const int64_t nOnset = iround (cfg.onsetHoldS / step);
        nHold = onsetHold (slow, voicedT, nOnset);
        onsetHold (fast, voicedT, nOnset);
        for (size_t k = 0; k < N; ++k)
            slow[k] = slow[k] + onTop;
    }
    release (e);
    std::vector<double> shift (N);
    for (size_t k = 0; k < N; ++k)
        shift[k] = composeShift (slow[k], fast[k], sP, D, cfg.snapCents);

    int64_t nOctErr = 0, nValid = 0, nValid0 = 0, nValid1 = 0, nValidRest = 0;
    for (size_t k = 0; k < N; ++k)
    {
        nOctErr += octErr[k];
        nValid0 += valid0[k];
        nValid1 += valid1[k];
        nValidRest += validRest[k];
        nValid += valid[k];
    }
    if (pitchOnly)
        dbg.state = PlanState::ok;
    dbg.pitchOnly = pitchOnly;
    dbg.K = K;
    dbg.kOctave = kOct;
    dbg.kSource = kSrc;
    dbg.transposeOnTopCents = onTop;
    dbg.nBoth = nBoth;
    dbg.nTrusted = nTrusted;
    dbg.nOctaveErr = nOctErr;
    dbg.nGrossGated = nGross;
    dbg.nValid = nValid;
    dbg.nOctaveFoldedTgt = nFoldT;
    dbg.nOctaveFoldedRef = nFoldR;
    dbg.nShortRunPoints = nValid0 - nValid1;
    dbg.nRestPoints = nValid1 - nValidRest;
    dbg.nFragmentPoints = nFrag;
    dbg.nIntentional = nIntent;
    dbg.nOk = nOk;
    dbg.nOnsetHolds = nHold;
    dbg.rigidSource = rsrc;
    if (layers)
    {
        // mirrors edit.automatic_layers: the plan's own arrays, the per-step arrays and the scalars
        edit::AutomaticLayers& L = *layers;
        L.step = step;
        L.n = N;
        L.slow = slow;
        L.fast = fast;
        if (keep)
        {
            L.wp = wp;
            L.c = c;
            L.r = rRef;
        }
        else
        {
            L.wp = std::move (wp);
            L.c = std::move (c);
            L.r = std::move (rRef);
        }
        L.rigid = rigid;
        L.ok = ok;
        L.voicedT = voicedT;
        const size_t M = N > 0 ? N - 1 : 0;
        L.rigidStep.resize (M);
        L.stepClass.resize (M);
        NearestFrame frame (fhop, nFrames);
        for (size_t k = 0; k < M; ++k)
        {
            const double sTau = (tau[k + 1] - tau[k]) / step;          // np.diff (tau) / step
            L.rigidStep[k] = (rigid[k] && std::fabs (sTau - 1.0) <= 1e-9) ? 1 : 0;
            L.stepClass[k] = classes[frame.at ((int64_t) k)];
        }
        L.energy.assign (tgt.energy, tgt.energy + nFrames);
        L.classes.assign (classes, classes + nFrames);
        L.featHop = fhop;
        L.params = P;
        L.config = cfg;
        L.gated = gated && ! pitchOnly;
        L.state = pitchOnly ? PlanState::ok : state;
        L.noReference = false;
        L.K = K;
    }
    if (keep)
    {
        dbg.weightTiming = std::move (Wg);
        dbg.dWanted = std::move (d);
        dbg.dWeighted = std::move (dW);
        dbg.dRigid = std::move (dRig);
        dbg.gLimited = std::move (g);
        dbg.cTgt = std::move (c);
        dbg.rRef = std::move (rRef);
        dbg.ds = std::move (ds);
        dbg.weightPitch = std::move (wp);
        dbg.ok = std::move (ok);
        dbg.gFull = std::move (gFull);
        dbg.both = std::move (both);
        dbg.trusted = std::move (trusted);
        dbg.foldT = std::move (useT);
        dbg.foldR = std::move (useR);
        dbg.octErr = std::move (octErr);
        dbg.gross = std::move (gross);
        dbg.grossMedian = em.empty() ? std::vector<double> (N, kNaN) : std::move (em);
        dbg.valid0 = std::move (valid0);
        dbg.validShort = valid1;
        dbg.validRest = validRest;
        dbg.valid = std::move (valid);
        dbg.far = std::move (far);
        dbg.other = std::move (other);
        dbg.on = std::move (on);
    }

    // ------------------------------------------------------------------ the plan
    out.stepS = dsp::kMapStepS;                          // Plan (step_s=C.MAP_STEP_S, ...)
    out.outTime = std::move (outTime);
    out.shiftCents = std::move (shift);
    out.rigid = std::move (rigid);
    out.edgeFadeS = cfg.edgeFadeS;
    out.shiftSlow = std::move (slow);
    out.shiftFast = std::move (fast);
    out.layers = std::move (layers);                     // null unless PlanOptions::layers
    return true;
}

} // namespace nazori::planner
