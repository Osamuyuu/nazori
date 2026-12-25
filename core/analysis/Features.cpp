// Port of proto/nazori/features.py (see Features.h). Each function names the Python function it mirrors; the numpy
// operation each line mirrors is noted where the summation order or the rounding matters (docs/port.md section 2).
#include "Features.h"

#include "../dsp/Common.h"
#include "../dsp/Fft.h"
#include "../dsp/Numeric.h"
#include "../dsp/Resample.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace nazori::analysis
{

const double kHpSos[2][6] = {
    { 0.9746715011476549, -1.9493430022953098, 0.9746715011476549, 1.0, -1.9639893509038986, 0.9643680015329213 },
    { 1.0, -2.0, 1.0, 1.0, -1.9847024413583025, 0.985085085402425 }
};

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double kPi = 3.141592653589793;     // np.pi
    constexpr int kNBins = kNFft / 2 + 1;           // 257

    /** np.clip (x, lo, hi) for a scalar: minimum (maximum (x, lo), hi), a NaN x passes through. */
    inline double npClip (double x, double lo, double hi) noexcept
    {
        if (std::isnan (x))
            return x;
        const double a = x > lo ? x : lo;
        return a < hi ? a : hi;
    }

    /** features.hz_to_mel / mel_to_hz (np.log10, np.power). */
    inline double hzToMel (double f) noexcept { return 2595.0 * std::log10 (1.0 + f / 700.0); }
    inline double melToHz (double m) noexcept { return 700.0 * (std::pow (10.0, m / 2595.0) - 1.0); }

    /** a[:, mask].sum (axis=1) for one row of a (N, ..) matrix: numpy keeps the selected columns column-major, so with
        two rows and more it adds column by column (sequential); a single row is one contiguous run (pairwise). */
    inline double selectedColumnsSum (const double* row, size_t n, size_t N) noexcept
    {
        return N == 1 ? dsp::npSum (row, n) : dsp::sequentialSum (row, n);
    }

    /** What features.measure returns: per frame, before the take's level and noise floor are known. */
    struct Measured
    {
        size_t n = 0;
        std::vector<double> ms;                 // window-weighted mean square
        std::vector<uint8_t> readable;          // 1: no non-finite sample in the window
        std::vector<double> mel;                // n x kNMels mel band powers
        std::vector<double> hfRatio;            // share of the power above kHfSplitHz
        std::vector<uint8_t> voiced;            // sampleF0's, 0 where not readable
        std::vector<double> semitones, slope;   // sampleF0's
    };
}

//==============================================================================
int64_t numFramesFor (int64_t numSamples, int64_t sr, double hopS) noexcept
{
    // mirrors features.n_frames_for
    const double dur = (double) numSamples / (double) sr;
    return (int64_t) std::floor (dur / hopS + 1e-9) + 1;
}

void melFilterbank (std::vector<double>& weights, std::vector<double>& centresHz)
{
    // mirrors features.mel_filterbank (sr 16000, n_fft 512, 40 mels, 80 .. 7600 Hz)
    const std::vector<double> mels = dsp::npLinspace (hzToMel (kMelFminHz), hzToMel (kMelFmaxHz), kNMels + 2);
    std::vector<double> edges (mels.size());
    for (size_t i = 0; i < mels.size(); ++i)
        edges[i] = melToHz (mels[i]);
    const double binHz = (double) dsp::kAnalysisSr / (double) kNFft;     // sr / float(n_fft) = 31.25
    weights.assign ((size_t) kNMels * kNBins, 0.0);
    for (int m = 0; m < kNMels; ++m)
    {
        const double lo = edges[(size_t) m], ce = edges[(size_t) m + 1], hi = edges[(size_t) m + 2];
        for (int k = 0; k < kNBins; ++k)
        {
            const double b = (double) k * binHz;
            const double up = (b - lo) / (ce - lo);
            const double down = (hi - b) / (hi - ce);
            const double mn = up < down ? up : down;      // np.minimum (no NaN here)
            weights[(size_t) m * kNBins + (size_t) k] = mn > 0.0 ? mn : 0.0;
        }
    }
    centresHz.assign (edges.begin() + 1, edges.end() - 1);
}

std::vector<double> dctMatrix (int nIn, int nOut)
{
    // mirrors features.dct_matrix: sqrt (2 / n) * cos (pi * k * (n + 0.5) / N), row 0 times sqrt (0.5)
    std::vector<double> d ((size_t) nIn * (size_t) nOut);
    const double s = std::sqrt (2.0 / (double) nIn);
    for (int k = 0; k < nOut; ++k)
        for (int n = 0; n < nIn; ++n)
            d[(size_t) k * nIn + n] = s * std::cos (kPi * (double) k * ((double) n + 0.5) / (double) nIn);
    const double h = std::sqrt (0.5);
    for (int n = 0; n < nIn; ++n)
        d[(size_t) n] *= h;
    return d;
}

std::vector<double> periodicHann (int n)
{
    // mirrors features.periodic_hann: 0.5 - 0.5 * np.cos (2.0 * np.pi * np.arange (n) / n)
    std::vector<double> w ((size_t) std::max (n, 0));
    for (int k = 0; k < n; ++k)
        w[(size_t) k] = 0.5 - 0.5 * std::cos ((2.0 * kPi) * (double) k / (double) n);
    return w;
}

//==============================================================================
void sampleF0 (const F0View& f0, size_t numFrames, double hopS, std::vector<uint8_t>& voiced,
               std::vector<double>& semitones, std::vector<double>& slope)
{
    // mirrors features._sample_f0
    voiced.assign (numFrames, 0);
    semitones.assign (numFrames, kNaN);
    slope.assign (numFrames, kNaN);
    const int64_t nf = (int64_t) f0.size;
    if (nf == 0)
        return;
    std::vector<uint8_t> fv ((size_t) nf);
    for (int64_t m = 0; m < nf; ++m)
        fv[(size_t) m] = (f0.voicingProb[m] >= kVoicingThreshold) && std::isfinite (f0.f0Cents[m]);
    const double h = f0.hopS;
    const double half = 0.5 * hopS;
    const double reg = kSlopeHalfS;
    std::vector<double> sel, tt, yy;
    // The window bounds (Python ints from np.ceil / np.floor, exact for any finite value) are kept as integral
    // doubles until they are clipped to [0, nf - 1]: the same decisions, and no float -> int conversion of a value
    // out of int64 range for an unusual F0 hop (tiny, huge or infinite).
    for (size_t k = 0; k < numFrames; ++k)
    {
        const double t = (double) k * hopS;
        double af = std::ceil ((t - half) / h - 1e-9);
        double bf = std::floor ((t + half) / h + 1e-9);
        if (bf < af)     // F0 hop coarser than the feature hop: nearest frame (ties rounded up)
        {
            const double c = npClip (std::floor (t / h + 0.5), 0.0, (double) (nf - 1));
            af = bf = c;
        }
        af = std::max (af, 0.0);                          // a = max (a, 0)
        bf = std::min (bf, (double) (nf - 1));            // b = min (b, nf - 1)
        if (! (af <= bf))                                 // b < a (or a NaN bound): nothing to sample
            continue;
        const int64_t a = (int64_t) af, b = (int64_t) bf;
        int64_t cnt = 0;
        sel.clear();
        for (int64_t m = a; m <= b; ++m)
            if (fv[(size_t) m])
            {
                ++cnt;
                sel.push_back (f0.f0Cents[m]);
            }
        if (cnt * 2 >= (b - a + 1) && cnt > 0)
        {
            voiced[k] = 1;
            semitones[k] = dsp::npMedianInPlace (sel.data(), sel.size()) / 100.0;     // np.median (...) / 100.0
        }
        // slope by regression over +-15 ms
        const double a2f = std::max (0.0, std::ceil ((t - reg) / h - 1e-9));
        const double b2f = std::min ((double) (nf - 1), std::floor ((t + reg) / h + 1e-9));
        if (b2f - a2f >= 2.0 && voiced[k])                // both in [0, nf - 1] then
        {
            const int64_t a2 = (int64_t) a2f, b2 = (int64_t) b2f;
            int64_t c2 = 0;
            for (int64_t m = a2; m <= b2; ++m)
                c2 += fv[(size_t) m] ? 1 : 0;
            if ((double) c2 >= 0.6 * (double) (b2 - a2 + 1) && c2 >= 3)
            {
                tt.clear();
                yy.clear();
                for (int64_t m = a2; m <= b2; ++m)
                    if (fv[(size_t) m])
                    {
                        tt.push_back ((double) m * h);              // (np.arange (a2, b2 + 1) * h)[s2]
                        yy.push_back (f0.f0Cents[m] / 100.0);
                    }
                const double tmean = dsp::npMean (tt.data(), tt.size());
                const double ymean = dsp::npMean (yy.data(), yy.size());
                // np.dot (tm, tm) and np.dot (tm, yy - yy.mean ()): OpenBLAS ddot in numpy (not reproducible);
                // here a sequential sum (tolerance in the parity test)
                double den = 0.0, num = 0.0;
                for (size_t q = 0; q < tt.size(); ++q)
                {
                    const double tm = tt[q] - tmean;
                    den += tm * tm;
                    num += tm * (yy[q] - ymean);
                }
                if (den > 0.0)
                    slope[k] = num / den * hopS;
            }
        }
    }
}

//==============================================================================
namespace
{
bool measure (const double* x, int64_t numSamples, double srIn, const F0View& f0, Measured& out, FeatureInfo* info,
              double hopS, const std::atomic<bool>* cancel)
{
    // mirrors features.measure (false: computeFeatures' refusals, or cancelled)
    auto cancelled = [cancel] { return cancel != nullptr && cancel->load (std::memory_order_relaxed); };
    // sr and hop_s go through int (round (...)) (the Python raises for NaN / inf there): finite and bounded here,
    // so the conversions are defined; the F0 hop only enters _sample_f0's index arithmetic, which is overflow-safe
    if (! (srIn > 0.0 && srIn <= kMaxFeatureSampleRate) || ! (hopS > 0.0 && hopS <= kMaxHopS) || numSamples < 0
        || (numSamples > 0 && x == nullptr) || (f0.size > 0 && (f0.f0Cents == nullptr || f0.voicingProb == nullptr))
        || ! (f0.hopS > 0.0))
        return false;
    const int64_t sr = dsp::iroundHalfEven (srIn);                         // int (round (sr))
    const int64_t hop = dsp::iroundHalfEven (hopS * dsp::kAnalysisSr);     // int (round (hop_s * ANALYSIS_SR))
    const int64_t win = dsp::iroundHalfEven (kWinS * dsp::kAnalysisSr);
    if (sr <= 0 || hop <= 0 || win != 400)
        return false;
    const int64_t n = numFramesFor (numSamples, sr, hopS);
    const size_t N = (size_t) n;

    // ---- non-finite samples: replaced by 0; the frames whose window touches one become silence
    std::vector<double> xm (x, x + numSamples);
    std::vector<uint8_t> badFrames (N, 0);
    int64_t nBad = 0;
    {
        std::vector<int64_t> cover (N + 1, 0);       // interval cover by a difference array
        for (int64_t i = 0; i < numSamples; ++i)
        {
            if (std::isfinite (xm[(size_t) i]))
                continue;
            ++nBad;
            xm[(size_t) i] = 0.0;
            const double tb = (double) i / (double) sr;
            const int64_t k0 = (int64_t) std::floor ((tb - 0.5 * kWinS) / hopS);
            const int64_t k1 = (int64_t) std::ceil ((tb + 0.5 * kWinS) / hopS);
            cover[(size_t) std::clamp<int64_t> (k0, 0, n)] += 1;
            cover[(size_t) std::clamp<int64_t> (k1 + 1, 0, n)] -= 1;
        }
        if (nBad > 0)
        {
            int64_t run = 0;
            for (size_t k = 0; k < N; ++k)
            {
                run += cover[k];
                badFrames[k] = run > 0;
            }
        }
    }
    if (info != nullptr)
    {
        info->nonFiniteSamples = nBad;
        info->silencedFrames = 0;
        for (size_t k = 0; k < N; ++k)
            info->silencedFrames += badFrames[k];
    }

    // ---- 16 kHz mono, static DC removed, 50 Hz high-pass
    if (cancelled())
        return false;
    std::vector<double> x16 = dsp::resample (xm.data(), numSamples, sr, dsp::kAnalysisSr);
    if (! x16.empty())
    {
        const double mean = dsp::npMean (x16.data(), x16.size());
        for (double& v : x16)
            v = v - mean;
        dsp::sosfilt (kHpSos, 2, x16.data(), x16.data(), x16.size());
    }
    const int64_t n16 = (int64_t) x16.size();
    if (cancelled())
        return false;

    // ---- windowed frames (features._frames: frame k covers samples [k*hop - win/2, k*hop + win/2)), FFT, power
    const std::vector<double> w = periodicHann ((int) win);
    double wsum2;
    {
        std::vector<double> w2 (w.size());
        for (size_t i = 0; i < w.size(); ++i)
            w2[i] = w[i] * w[i];
        wsum2 = dsp::npSum (w2.data(), w2.size());                       // float ((w ** 2).sum ())
    }
    std::vector<double> fb, centres;
    melFilterbank (fb, centres);
    // the non-zero range of every triangle (the zero weights add exact zeros to numpy's dense product)
    int bLo[kNMels], bHi[kNMels];
    for (int m = 0; m < kNMels; ++m)
    {
        bLo[m] = kNBins;
        bHi[m] = -1;
        for (int b = 0; b < kNBins; ++b)
            if (fb[(size_t) m * kNBins + (size_t) b] != 0.0)
            {
                bLo[m] = std::min (bLo[m], b);
                bHi[m] = std::max (bHi[m], b);
            }
    }
    // hf_bins = np.arange (257) * (ANALYSIS_SR / float (N_FFT)) >= HF_SPLIT_HZ: bins hb .. 256 (hb = 128)
    int hb = 0;
    while (hb < kNBins && ! ((double) hb * ((double) dsp::kAnalysisSr / (double) kNFft) >= kHfSplitHz))
        ++hb;
    const int64_t half = win / 2;
    const dsp::RealFft fft (kNFft);
    auto ws = fft.makeWorkspace();
    std::vector<double> frame ((size_t) kNFft, 0.0), sq ((size_t) win);
    std::vector<dsp::Complex> spec ((size_t) kNBins);
    std::vector<double> p ((size_t) kNBins);                             // pw: the power spectrum of one frame
    out.ms.resize (N);
    out.mel.resize (N * kNMels);
    out.hfRatio.resize (N);
    for (size_t k = 0; k < N; ++k)
    {
        if ((k & 2047) == 0 && cancelled())
            return false;
        const int64_t s0 = (int64_t) k * hop - half;
        for (int64_t m = 0; m < win; ++m)
        {
            const int64_t idx = s0 + m;
            const double v = (idx >= 0 && idx < n16) ? x16[(size_t) idx] : 0.0;
            const double fw = v * w[(size_t) m];                          // frw = fr * w[None, :]
            frame[(size_t) m] = fw;
            sq[(size_t) m] = fw * fw;                                     // frw ** 2
        }
        out.ms[k] = dsp::npSum (sq.data(), sq.size()) / wsum2;           // (frw ** 2).sum (axis=1) / ...
        fft.forward (frame.data(), spec.data(), ws);                     // np.fft.rfft (frw, n=512, axis=1)
        for (int b = 0; b < kNBins; ++b)
        {
            const double re = spec[(size_t) b].real(), im = spec[(size_t) b].imag();
            p[(size_t) b] = re * re + im * im;                           // spec.real ** 2 + spec.imag ** 2
        }
        double* r = out.mel.data() + k * kNMels;
        for (int m = 0; m < kNMels; ++m)
        {
            // pw @ fb.T: OpenBLAS dgemm in numpy (not reproducible); here a sequential sum in bin order
            double acc = 0.0;
            const double* wm = fb.data() + (size_t) m * kNBins;
            for (int b = bLo[m]; b <= bHi[m]; ++b)
                acc += p[(size_t) b] * wm[b];
            r[m] = acc;
        }
        // pw[:, hf_bins].sum (axis=1) / np.maximum (pw.sum (axis=1), 1e-30)
        const double hfSum = selectedColumnsSum (p.data() + hb, (size_t) (kNBins - hb), N);
        const double all = dsp::npSum (p.data(), kNBins);
        out.hfRatio[k] = hfSum / (all > 1e-30 ? all : 1e-30);
    }
    if (cancelled())
        return false;

    // ---- voicing and pitch from the F0 track
    sampleF0 (f0, N, hopS, out.voiced, out.semitones, out.slope);
    out.readable.resize (N);
    for (size_t k = 0; k < N; ++k)
    {
        out.readable[k] = badFrames[k] ? 0 : 1;                          // ~bad_frames
        out.voiced[k] = out.voiced[k] && ! badFrames[k] ? 1 : 0;         // voiced & ~bad_frames
    }
    out.n = N;
    return true;
}

/** features._features (measured, slice (first, last)): the frames first .. last - 1 as a take, i.e. features.relative
    (level and mel band powers relative to the take's own) and features.classify (noise floor, onset strength, classes).
    False (out untouched) only when cancelled. */
bool featuresOf (const Measured& m, size_t first, size_t last, double hopS, Features& out, const std::atomic<bool>* cancel)
{
    const size_t N = last - first;
    const double* ms = m.ms.data() + first;
    // ---- frame level (dBFS of the window-weighted mean square) relative to the take's 95th percentile
    std::vector<double> db (N);
    for (size_t k = 0; k < N; ++k)
        db[k] = 10.0 * std::log10 (ms[k] + kDbEps);
    const double topAll = dsp::npPercentile (db.data(), N, kEnergyTopPct);
    // digital silence (edited takes: exact zeros) must not pull the noise floor down; frames with non-finite input
    // are dead too
    std::vector<double> level (N);
    for (size_t k = 0; k < N; ++k)
    {
        const bool live = ms[k] > kDigitalSilenceMs && db[k] > topAll - kFloorBelowTopDb && m.readable[first + k];
        level[k] = live ? 1.0 + (db[k] - topAll) / kMinRangeDb : kEnergyDead;
    }
    // ---- mel band powers relative to the take's reference power (95th percentile of the frames' band sums)
    std::vector<double> mel (m.mel.begin() + (ptrdiff_t) (first * kNMels), m.mel.begin() + (ptrdiff_t) (last * kNMels));
    std::vector<double> melRowSum (N);
    for (size_t k = 0; k < N; ++k)
        melRowSum[k] = dsp::npSum (mel.data() + k * kNMels, kNMels);     // mel.sum (axis=1)
    // ref_pow = max (P95 of the band sums, 1e-20); melrel = mel / ref_pow (the envelope this take keeps)
    const double refPow = std::max (dsp::npPercentile (melRowSum.data(), N, kEnergyTopPct), 1e-20);
    for (double& v : mel)
        v = v / refPow;

    // ---- noise floor (features.classify from here on)
    const uint8_t* voiced = m.voiced.data() + first;
    const double floor = takeFloor (level.data(), mel.data(), kNMels, voiced, N, hopS);
    std::vector<double> energy (N);                                   // 0 = the take's noise floor, 1 = its top
    normaliseEnergy (level.data(), N, floor, energy.data());

    // ---- the take's own onset strength (fixed floor): frame classes and the time map's event flags
    if (cancel != nullptr && cancel->load (std::memory_order_relaxed))
        return false;
    std::vector<double> lm (N * kNMels);
    const double melFloor = kMelFloorRel / kNMels;                         // MEL_FLOOR_REL / N_MELS
    for (size_t i = 0; i < lm.size(); ++i)
        lm[i] = std::log (mel[i] + melFloor);
    std::vector<double> raw, onset;
    onsetStrength (lm.data(), energy.data(), N, hopS, raw, onset);
    std::vector<double>().swap (lm);

    // ---- frame classes
    std::vector<double> st (m.semitones.begin() + (ptrdiff_t) first, m.semitones.begin() + (ptrdiff_t) last);
    std::vector<double> slope (m.slope.begin() + (ptrdiff_t) first, m.slope.begin() + (ptrdiff_t) last);
    std::vector<int8_t> classes (N, dsp::kClsSilence);
    std::vector<uint8_t> vOk (N);
    {
        std::vector<uint8_t> burstNow (N);
        for (size_t k = 0; k < N; ++k)
            burstNow[k] = (raw[k * kNOnsetBands + 1] + raw[k * kNOnsetBands + 2]) >= kBurstOnset;
        for (size_t k = 0; k < N; ++k)
        {
            const double hfRatio = m.hfRatio[first + k];
            const bool burst = burstNow[k] || (k > 0 && burstNow[k - 1]);    // the burst frame and the next one
            const bool ok = voiced[k] && energy[k] >= kVoicedMinE;
            const bool sil = ! ok && energy[k] < kSilenceE;
            const bool unv = ! ok && ! sil;
            const bool cons = unv && (hfRatio >= kConsonantHfRatio || energy[k] >= kConsonantE || burst);
            vOk[k] = ok;
            if (ok)
                classes[k] = dsp::kClsVoiced;
            else if (cons)
                classes[k] = dsp::kClsConsonant;
            else if (unv)
                classes[k] = dsp::kClsBreath;
            if (! ok)
            {
                st[k] = kNaN;
                slope[k] = kNaN;
            }
        }
    }

    out.hopS = hopS;
    out.n = N;
    out.envelope = std::move (mel);                 // melrel: n x kNMels relative band powers
    out.onset = std::move (onset);
    out.energy = std::move (level);                 // the frame level (ownEnergy gives the normalised energy)
    out.voiced = std::move (vOk);
    out.semitones = std::move (st);
    out.slope = std::move (slope);
    out.classes = std::move (classes);
    out.floor = floor;
    return true;
}
}

bool computeFeatures (const double* x, int64_t numSamples, double sr, const F0View& f0, Features& out,
                      FeatureInfo* info, double hopS, const std::atomic<bool>* cancel)
{
    // mirrors features.compute
    Measured m;
    return measure (x, numSamples, sr, f0, m, info, hopS, cancel) && featuresOf (m, 0, m.n, hopS, out, cancel);
}

bool computeFeaturesPart (const double* x, int64_t numSamples, double sr, const F0View& f0, int64_t first,
                          int64_t count, Features& whole, Features& part, FeatureInfo* info, double hopS,
                          const std::atomic<bool>* cancel)
{
    // mirrors features.compute_part (first, count >= 0: slice (first, first + n) of the frames)
    Measured m;
    if (first < 0 || count < 0 || ! measure (x, numSamples, sr, f0, m, info, hopS, cancel))
        return false;
    const size_t a = std::min ((size_t) first, m.n), b = a + std::min ((size_t) count, m.n - a);
    if (a == b)
        return false;                               // no frame: the Python fails on it (np.percentile of nothing)
    Features p, w;
    if (! featuresOf (m, 0, m.n, hopS, w, cancel) || ! featuresOf (m, a, b, hopS, p, cancel))
        return false;
    whole = std::move (w);
    part = std::move (p);
    return true;
}

//==============================================================================
// energy scale, noise floor, onset strength, pair floor, pair view

double energyFloor (const double* level, size_t n)
{
    // mirrors features.energy_floor
    if (n == 0)
        return kLowestFloor;
    size_t live = 0;
    for (size_t k = 0; k < n; ++k)
        live += level[k] > kEnergyLiveMin ? 1 : 0;
    const bool useLive = (double) live >= std::max (10.0, 0.05 * (double) n);     // live.sum () >= max (10, 0.05 n)
    std::vector<double> pool;
    pool.reserve (useLive ? live : n);
    for (size_t k = 0; k < n; ++k)
        if (! useLive || level[k] > kEnergyLiveMin)
            pool.push_back (level[k]);
    const double p = dsp::npPercentile (pool.data(), pool.size(), kEnergyFloorPct);
    return kLowestFloor > p ? kLowestFloor : p;                                    // max (p, LOWEST_FLOOR)
}

std::vector<double> noiseBound (const double* bands, size_t width, const double* level, size_t n)
{
    // mirrors features.noise_bound
    const size_t g = (size_t) kBoundGuardFrames;
    std::vector<uint8_t> live (n), inner (n, 0);
    for (size_t k = 0; k < n; ++k)
        live[k] = level[k] > kEnergyLiveMin ? 1 : 0;
    size_t nInner = 0;
    for (size_t k = g; k + g < n; ++k)                     // no dead frame within +-g (outside the take: dead)
    {
        bool all = true;
        for (size_t q = k - g; q <= k + g; ++q)
            all = all && live[q] != 0;
        inner[k] = all ? 1 : 0;
        nInner += all ? 1 : 0;
    }
    const std::vector<uint8_t>& read = nInner >= (size_t) kBoundFrames ? inner : live;
    std::vector<size_t> q;                                 // the rows q = bands[read]
    for (size_t k = 0; k < n; ++k)
        if (read[k])
            q.push_back (k);
    std::vector<double> out (width, 0.0);
    if (q.empty())
        return out;
    const size_t m = std::min (q.size(), (size_t) kBoundFrames);
    std::vector<double> s (width);
    for (size_t k = 0; k + m <= q.size(); ++k)
    {
        const double* r0 = bands + q[k] * width;
        std::copy (r0, r0 + width, s.begin());             // s = q[k] + q[k + 1] + .. in this order
        for (size_t j = 1; j < m; ++j)
        {
            const double* rj = bands + q[k + j] * width;
            for (size_t b = 0; b < width; ++b)
                s[b] += rj[b];
        }
        for (size_t b = 0; b < width; ++b)
        {
            const double v = s[b] / (double) m;            // (s / m).min (axis=0), a NaN wins
            if (k == 0 || v < out[b] || std::isnan (v))
                out[b] = v;
        }
    }
    for (double& v : out)
        v = kBoundFactor * v;
    return out;
}

namespace
{
    /** features._bound_level of a noise bound: its band sum in the units of Features::energy. */
    double boundLevel (const std::vector<double>& bound) noexcept
    {
        const double sum = dsp::npSum (bound.data(), bound.size());
        return 1.0 + 10.0 * std::log10 (1e-30 > sum ? 1e-30 : sum) / kMinRangeDb;
    }

    /** features._long_run_frames (mask, hop_s): 1 per frame inside a run of mask of at least floor (kNoiseRunS / hop
        + 0.5) frames, without floor (kNoiseEdgeS / hop + 0.5) frames at either end. */
    std::vector<uint8_t> longRunFrames (const std::vector<uint8_t>& mask, double hopS)
    {
        const auto n = (int64_t) mask.size();
        std::vector<uint8_t> out ((size_t) n, 0);
        const double runD = std::floor (kNoiseRunS / hopS + 0.5), edgeD = std::floor (kNoiseEdgeS / hopS + 0.5);
        if (! (std::isfinite (runD) && std::isfinite (edgeD) && runD < 1e15 && edgeD < 1e15))
            return out;                                    // an unusable hop (the Python fails on it)
        const auto run = (int64_t) runD, edge = (int64_t) edgeD;
        auto pyIndex = [n] (int64_t v) {                   // a Python slice bound: negative counts from the end
            if (v < 0)
                v += n;
            return v < 0 ? (int64_t) 0 : (v > n ? n : v);
        };
        int64_t k = 0;
        while (k < n)
        {
            if (! mask[(size_t) k])
            {
                ++k;
                continue;
            }
            int64_t e = k;
            while (e < n && mask[(size_t) e])
                ++e;
            if (e - k >= run)
                for (int64_t q = pyIndex (k + edge); q < pyIndex (e - edge); ++q)     // out[k + edge: e - edge] = True
                    out[(size_t) q] = 1;
            k = e;
        }
        return out;
    }

    /** features.view_floor with the noise bound at hand (noiseProfile needs both). */
    double viewFloor (const Features& f, const std::vector<double>& bound)
    {
        const double own = floorOf (f), b = boundLevel (bound);
        const double fl = b < own ? b : own;               // min (floor_of (f), _bound_level (...))
        return kLowestFloor > fl ? kLowestFloor : fl;      // max (.., LOWEST_FLOOR)
    }

    size_t bandCount (const Features& f) noexcept { return f.n > 0 ? f.envelope.size() / f.n : (size_t) kNMels; }
}

double takeFloor (const double* level, const double* bands, size_t width, const uint8_t* voiced, size_t n, double hopS)
{
    // mirrors features.take_floor
    double fl = energyFloor (level, n);
    if (n == 0)
        return fl;
    // more than kFloorVoicedShare of the frames at this floor are voiced
    auto inVoice = [&] (double floor) {
        const double a = 1.0 - floor;
        const double top = floor + kVoicedMinE * (1.0 > a ? 1.0 : a);               // max (1.0 - floor, 1.0)
        int64_t at = 0, atVoiced = 0;
        for (size_t k = 0; k < n; ++k)
            if (level[k] > kEnergyLiveMin && level[k] < top)
            {
                ++at;
                atVoiced += voiced[k] ? 1 : 0;
            }
        return (double) atVoiced > kFloorVoicedShare * (double) at;
    };
    std::vector<uint8_t> quiet (n);
    {
        const double a = 1.0 - fl;
        const double top = fl + kSilenceE * (1.0 > a ? 1.0 : a);
        for (size_t k = 0; k < n; ++k)
            quiet[k] = (level[k] > kEnergyLiveMin && ! voiced[k] && level[k] < top) ? 1 : 0;
    }
    const std::vector<uint8_t> pause = longRunFrames (quiet, hopS);
    std::vector<double> pool;
    for (size_t k = 0; k < n; ++k)
        if (pause[k])
            pool.push_back (level[k]);
    if ((int64_t) pool.size() >= kNoiseMinFrames)
    {
        if (inVoice (fl))
        {
            const double p = dsp::npPercentile (pool.data(), pool.size(), kEnergyFloorPct);
            fl = p < fl ? p : fl;                                                    // min (fl, ..)
        }
    }
    else
    {
        const double b = boundLevel (noiseBound (bands, width, level, n));
        fl = b < fl ? b : fl;
        if (inVoice (fl))
        {
            const double lower = 1.0 - kFloorNoNoiseDb / kMinRangeDb;
            fl = lower < fl ? lower : fl;
        }
    }
    return kLowestFloor > fl ? kLowestFloor : fl;                                    // max (fl, LOWEST_FLOOR)
}

double floorOf (const Features& f)
{
    // mirrors features.floor_of
    return std::isfinite (f.floor) ? f.floor : energyFloor (f.energy.data(), f.energy.size());
}

double viewFloor (const Features& f)
{
    // mirrors features.view_floor
    return viewFloor (f, noiseBound (f.envelope.data(), bandCount (f), f.energy.data(), f.energy.size()));
}

void normaliseEnergy (const double* level, size_t n, double floor, double* out) noexcept
{
    // mirrors features._normalise_energy: clip ((level - floor) / max (1 - floor, 1), 0, 1.5)
    const double a = 1.0 - floor;
    const double den = 1.0 > a ? 1.0 : a;                                          // max (1.0 - floor, 1.0)
    for (size_t k = 0; k < n; ++k)
        out[k] = npClip ((level[k] - floor) / den, 0.0, 1.5);
}

std::vector<double> ownEnergy (const Features& f)
{
    // mirrors features.own_energy
    std::vector<double> e (f.energy.size());
    normaliseEnergy (f.energy.data(), f.energy.size(), floorOf (f), e.data());
    return e;
}

void onsetStrength (const double* lm, const double* energy, size_t N, double hopS, std::vector<double>& raw,
                    std::vector<double>& onset)
{
    // mirrors features._onset_strength: SuperFlux-style flux (lag ONSET_LAG_FRAMES, maximum filter over +-1 band on
    // the lagged frame), 3 bands, each divided by its 98th percentile of the non-zero values and clipped to 1.5;
    // decayed = peak-hold decay to 10 % in ONSET_DECAY_S
    std::vector<double> fb, centres;
    melFilterbank (fb, centres);
    int bandOf[kNMels];
    for (int m = 0; m < kNMels; ++m)
        bandOf[m] = (int) dsp::npDigitize (centres[(size_t) m], kOnsetBandEdgesHz, 2);   // np.digitize
    raw.assign (N * kNOnsetBands, 0.0);
    {
        std::vector<double> flux ((size_t) kNMels), pmax ((size_t) kNMels), sel;
        for (size_t k = 0; k < N; ++k)
        {
            // prev[:lag] = lm[:1]; prev[lag:] = lm[:-lag]
            const size_t pk = k >= (size_t) kOnsetLagFrames ? k - (size_t) kOnsetLagFrames : 0;
            const double* prev = lm + pk * kNMels;
            const double* cur = lm + k * kNMels;
            for (int m = 0; m < kNMels; ++m)          // maximum filter over +-1 band on the lagged frame
            {
                double v = prev[m];
                if (m > 0 && prev[m - 1] > v) v = prev[m - 1];
                if (m + 1 < kNMels && prev[m + 1] > v) v = prev[m + 1];
                pmax[(size_t) m] = v;
            }
            for (int m = 0; m < kNMels; ++m)
            {
                const double d = cur[m] - pmax[(size_t) m];
                flux[(size_t) m] = d > 0.0 ? d : 0.0;      // np.maximum (0.0, lm - pmax)
            }
            for (int b = 0; b < kNOnsetBands; ++b)
            {
                sel.clear();
                for (int m = 0; m < kNMels; ++m)
                    if (bandOf[m] == b)
                        sel.push_back (flux[(size_t) m]);
                raw[k * kNOnsetBands + (size_t) b] = selectedColumnsSum (sel.data(), sel.size(), N);
            }
            if (energy[k] < kSilenceE * 0.5)                  // no onsets in the noise floor
                for (int b = 0; b < kNOnsetBands; ++b)
                    raw[k * kNOnsetBands + (size_t) b] = 0.0;
        }
    }
    {
        std::vector<double> nz;
        for (int b = 0; b < kNOnsetBands; ++b)
        {
            nz.clear();
            for (size_t k = 0; k < N; ++k)
                if (raw[k * kNOnsetBands + (size_t) b] > 0.0)
                    nz.push_back (raw[k * kNOnsetBands + (size_t) b]);
            double scale = 1.0;
            if (nz.size() >= 10)
                scale = dsp::npPercentile (nz.data(), nz.size(), 98.0);
            else if (! nz.empty())
                scale = dsp::npMax (nz.data(), nz.size());
            const double sc = std::max (scale, 1e-9);
            for (size_t k = 0; k < N; ++k)
                raw[k * kNOnsetBands + (size_t) b] = npClip (raw[k * kNOnsetBands + (size_t) b] / sc, 0.0, 1.5);
        }
    }
    const double decay = std::pow (0.1, hopS / kOnsetDecayS);             // 0.1 ** (hop_s / ONSET_DECAY_S)
    onset = raw;
    for (size_t k = 1; k < N; ++k)                                         // features._peak_hold_decay
        for (int b = 0; b < kNOnsetBands; ++b)
        {
            const double d = decay * onset[(k - 1) * kNOnsetBands + (size_t) b];
            double& y = onset[k * kNOnsetBands + (size_t) b];
            y = y > d ? y : d;                                             // np.maximum (no NaN here)
        }
}

std::vector<uint8_t> noiseFrames (const Features& f)
{
    // mirrors features.noise_frames
    std::vector<uint8_t> silence (f.classes.size());
    for (size_t k = 0; k < silence.size(); ++k)
        silence[k] = f.classes[k] == dsp::kClsSilence ? 1 : 0;
    std::vector<uint8_t> out = longRunFrames (silence, f.hopS);
    for (size_t k = 0; k < out.size(); ++k)
        out[k] = (out[k] && k < f.energy.size() && f.energy[k] > kEnergyLiveMin) ? 1 : 0;
    return out;
}

void noiseProfile (const Features& f, std::vector<double>& bandNoise, double& viewFloorOut, int64_t& count)
{
    // mirrors features.noise_profile
    const std::vector<uint8_t> nz = noiseFrames (f);
    count = 0;
    for (const uint8_t v : nz)
        count += v;
    const size_t width = bandCount (f);
    const std::vector<double> bound = noiseBound (f.envelope.data(), width, f.energy.data(), f.energy.size());
    viewFloorOut = viewFloor (f, bound);
    bandNoise.assign (width, 0.0);
    if (count < kNoiseMinFrames)
        return;
    std::vector<double> col ((size_t) count);
    for (size_t c = 0; c < width; ++c)                     // np.median (f.envelope[nz], axis=0), column by column
    {
        size_t q = 0;
        for (size_t k = 0; k < nz.size(); ++k)
            if (nz[k])
                col[q++] = f.envelope[k * width + c];
        const double med = dsp::npMedianInPlace (col.data(), col.size());
        bandNoise[c] = (med <= bound[c] || std::isnan (med)) ? med : bound[c];           // np.minimum
    }
}

PairFloor pairFloor (const Features& ft, const Features& fr, double mask)
{
    // mirrors features.pair_floor
    std::vector<double> nbt, nbr;
    double flt = 0.0, flr = 0.0;
    int64_t nt = 0, nr = 0;
    noiseProfile (ft, nbt, flt, nt);
    noiseProfile (fr, nbr, flr, nr);
    const size_t width = nbt.size();
    PairFloor p;
    p.band.assign (width, kMelFloorRel / (double) width);                // np.full (width, MEL_FLOOR_REL / width)
    const bool haveT = nt >= kNoiseMinFrames, haveR = nr >= kNoiseMinFrames;
    if (mask > 0.0)
    {
        for (size_t b = 0; b < width; ++b)
        {
            // np.maximum (base, mask * np.maximum (nbt, nbr)) with numpy's NaN rule: (a >= b or isnan (a)) ? a : b
            const double x = b < nbr.size() ? nbr[b] : std::numeric_limits<double>::quiet_NaN();
            const double m = (nbt[b] >= x || std::isnan (nbt[b])) ? nbt[b] : x;
            const double v = mask * m;
            p.band[b] = (p.band[b] >= v || std::isnan (p.band[b])) ? p.band[b] : v;
        }
        // max (cand): the view floors of the takes that have a noise estimate (the first of equal ones)
        if (haveT && haveR)
        {
            p.hasEnergy = true;
            p.energy = flr > flt ? flr : flt;
        }
        else if (haveT || haveR)
        {
            p.hasEnergy = true;
            p.energy = haveT ? flt : flr;
        }
    }
    auto db = [] (double v) { return 10.0 * std::log10 (1e-30 > v ? 1e-30 : v); };   // 10 log10 (max (v, 1e-30))
    const double nan = std::numeric_limits<double>::quiet_NaN();
    auto& in = p.info;
    in.mask = mask;
    in.noiseFramesTgt = nt;
    in.noiseFramesRef = nr;
    in.noiseDbTgt = haveT ? db (dsp::npSum (nbt.data(), nbt.size())) : nan;
    in.noiseDbRef = haveR ? db (dsp::npSum (nbr.data(), nbr.size())) : nan;
    in.rangeDbTgt = (1.0 - flt) * kMinRangeDb;
    in.rangeDbRef = (1.0 - flr) * kMinRangeDb;
    in.pairRangeDb = p.hasEnergy ? (1.0 - p.energy) * kMinRangeDb : nan;
    in.bandFloorDb = db (dsp::npSum (p.band.data(), p.band.size()));
    return p;
}

bool pairView (const Features& f, const PairFloor& floor, Features& out)
{
    // mirrors features.pair_view
    const size_t N = f.n;
    const size_t W = N > 0 ? f.envelope.size() / N : floor.band.size();
    if (floor.band.size() != W || W != (size_t) kNMels || f.energy.size() != N || f.voiced.size() != N
        || f.classes.size() != N || f.semitones.size() != N || f.slope.size() != N || f.envelope.size() != N * W)
        return false;                                      // the onset bands need the 40 mel columns (the Python raises)
    double fl = viewFloor (f);
    if (floor.hasEnergy)
        fl = floor.energy > fl ? floor.energy : fl;        // max (fl, float (floor.energy))
    std::vector<double> energy (N);
    normaliseEnergy (f.energy.data(), N, fl, energy.data());
    std::vector<double> lm (N * W);
    for (size_t k = 0; k < N; ++k)
        for (size_t b = 0; b < W; ++b)
            lm[k * W + b] = std::log (f.envelope[k * W + b] + floor.band[b]);     // log (envelope + band[None, :])
    // cepstral envelope: lm @ dct_matrix (W, N_CEPS + 1).T (BLAS in numpy; sequential here), columns 1..12
    const std::vector<double> dct = dctMatrix ((int) W, kNCeps + 1);
    std::vector<double> env (N * kNCeps);
    for (size_t k = 0; k < N; ++k)
    {
        const double* l = lm.data() + k * W;
        for (int c = 1; c <= kNCeps; ++c)
        {
            double acc = 0.0;
            const double* d = dct.data() + (size_t) c * W;
            for (size_t m = 0; m < W; ++m)
                acc += l[m] * d[m];
            env[k * kNCeps + (size_t) (c - 1)] = acc;
        }
    }
    {
        // mu = env[active].mean (axis=0) if active.sum () >= 5 else (env.mean (axis=0) if len (env) else zeros)
        size_t nAct = 0;
        for (size_t k = 0; k < N; ++k)
            nAct += energy[k] >= kSilenceE ? 1 : 0;
        const bool useActive = nAct >= 5;
        std::vector<double> act;
        act.reserve ((useActive ? nAct : N) * kNCeps);
        for (size_t k = 0; k < N; ++k)
            if (! useActive || energy[k] >= kSilenceE)
                act.insert (act.end(), env.begin() + (ptrdiff_t) (k * kNCeps), env.begin() + (ptrdiff_t) ((k + 1) * kNCeps));
        const size_t rows = act.size() / kNCeps;
        double mu[kNCeps] = {};
        if (rows > 0)
            for (int c = 0; c < kNCeps; ++c)    // .mean (axis=0): rows added in order, / count
                mu[c] = dsp::sequentialSum (act.data() + c, rows, kNCeps) / (double) rows;
        for (size_t k = 0; k < N; ++k)
            for (int c = 0; c < kNCeps; ++c)
                env[k * kNCeps + (size_t) c] = env[k * kNCeps + (size_t) c] - mu[c];
    }
    std::vector<double> raw, onset;
    onsetStrength (lm.data(), energy.data(), N, f.hopS, raw, onset);
    std::vector<uint8_t> voiced (N);
    std::vector<int8_t> classes (N);
    std::vector<double> st (N), sl (N);
    for (size_t k = 0; k < N; ++k)
    {
        const bool v = f.voiced[k] != 0 && energy[k] >= kVoicedMinE;
        const bool sil = ! v && energy[k] < kSilenceE;
        voiced[k] = v ? 1 : 0;
        // soft sound that the view floor brings back is breath, whatever silenced it in the take's own classes
        const int8_t own = f.classes[k] == dsp::kClsSilence ? (int8_t) dsp::kClsBreath : f.classes[k];
        classes[k] = sil ? (int8_t) dsp::kClsSilence : own;
        st[k] = v ? f.semitones[k] : kNaN;
        sl[k] = v ? f.slope[k] : kNaN;
    }
    out.hopS = f.hopS;
    out.n = N;
    out.envelope = std::move (env);
    out.onset = std::move (onset);
    out.energy = std::move (energy);
    out.voiced = std::move (voiced);
    out.semitones = std::move (st);
    out.slope = std::move (sl);
    out.classes = std::move (classes);
    out.floor = kNaN;
    return true;
}

//==============================================================================
Features coarsen (const Features& f)
{
    // mirrors features.coarsen
    const int64_t n = (int64_t) f.n;
    const int64_t nc = n > 0 ? (n - 1) / 2 + 1 : 0;      // (n - 1) // 2 + 1 (n >= 1 always from computeFeatures)
    Features c;
    c.hopS = 2.0 * f.hopS;
    c.n = (size_t) nc;
    const size_t ce = f.n > 0 ? f.envelope.size() / f.n : (size_t) kNCeps;
    const size_t co = f.n > 0 ? f.onset.size() / f.n : (size_t) kNOnsetBands;
    c.envelope.resize ((size_t) nc * ce);
    c.onset.resize ((size_t) nc * co);
    c.energy.resize ((size_t) nc);
    c.voiced.resize ((size_t) nc);
    c.semitones.resize ((size_t) nc);
    c.slope.resize ((size_t) nc);
    c.classes.resize ((size_t) nc);
    for (int64_t j = 0; j < nc; ++j)
    {
        const size_t cj = (size_t) (2 * j);
        const size_t im = (size_t) std::max<int64_t> (2 * j - 1, 0), ip = (size_t) std::min<int64_t> (2 * j + 1, n - 1);
        const double wm = (2 * j - 1 >= 0) ? 0.25 : 0.0;
        const double wp = (2 * j + 1 <= n - 1) ? 0.25 : 0.0;
        const double wsum = 0.5 + wm + wp;
        auto tri = [&] (double a, double am, double ap) { return (0.5 * a + wm * am + wp * ap) / wsum; };
        for (size_t q = 0; q < ce; ++q)
            c.envelope[(size_t) j * ce + q] = tri (f.envelope[cj * ce + q], f.envelope[im * ce + q], f.envelope[ip * ce + q]);
        c.energy[(size_t) j] = tri (f.energy[cj], f.energy[im], f.energy[ip]);
        for (size_t q = 0; q < co; ++q)
        {
            // np.maximum (np.maximum (onset[c], onset[im]), onset[ip]) (no NaN here)
            double v = f.onset[cj * co + q];
            const double a = f.onset[im * co + q], b = f.onset[ip * co + q];
            v = v > a ? v : a;
            v = v > b ? v : b;
            c.onset[(size_t) j * co + q] = v;
        }
        double st = f.semitones[cj];
        if (! std::isfinite (st) && f.voiced[cj])
        {
            // np.nanmean of the two neighbours (never reached with features.compute output: voiced frames have
            // finite semitones)
            const double nb[2] = { f.semitones[im], f.semitones[ip] };
            st = dsp::npNanMean (nb, 2);
        }
        c.semitones[(size_t) j] = st;
        c.voiced[(size_t) j] = f.voiced[cj];
        c.slope[(size_t) j] = f.slope[cj] * 2.0;
        c.classes[(size_t) j] = f.classes[cj];
    }
    return c;
}

} // namespace nazori::analysis
