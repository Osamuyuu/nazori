// NazoriDump subcommands that test the port's infrastructure (core/dsp, core/io) against numpy / scipy:
// tools/parity/check_infra.py drives them.
//
//   resample <in> <out>  in: x (float64 1-D) and sr_in / sr_out (int64: common.resample) or up / down (int64:
//                        resample_poly) -> y, up, down, half_len, ms; --filter also writes h (the designed filter)
//   fft      <in> <out>  in: n (int64); x (float64 (count, len)) -> re, im (count, n/2+1), ms_fwd;
//                        Xre / Xim ((count, k)) -> xi (count, n) = irfft, ms_inv; cre / cim ((count, n)) ->
//                        Fre / Fim (complex forward) and Bre / Bim (complex inverse, unscaled);
//                        --threads T also runs the forward rfft of x on T threads (one workspace each) and writes
//                        mt_mismatch (number of values that differ from the single-thread result)
//   numeric  <in> <out>  the Numeric.h / Common.h helpers on the inputs check_infra.py writes (see below)
//   dumpio   <in> <out>  writes every input array back, plus arrays of every dtype with known contents (cpp_*)
#include "DumpTool.h"

#include "../core/dsp/Common.h"
#include "../core/dsp/Fft.h"
#include "../core/dsp/Numeric.h"
#include "../core/dsp/Resample.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <thread>

using namespace nazori;
using namespace nazori::dumptool;

namespace
{
    /** Reads <in.nzd> and remembers <out.nzd>: kOk, kUsage (arguments missing) or kError (unreadable input). */
    int openFiles (const char* cmd, const std::vector<std::string>& args, io::ArrayDump& in, std::string& outPath)
    {
        const Args a = parseArgs (args);
        if (a.positional.size() < 2)
        {
            std::fprintf (stderr, "usage: NazoriDump %s <in.nzd> <out.nzd>\n", cmd);
            return kUsage;
        }
        outPath = a.positional[1];
        return loadInput (a.positional[0], in) ? kOk : kError;
    }

    int64_t rows (const std::vector<int64_t>& shape) { return shape.size() >= 2 ? shape[0] : 1; }
    int64_t cols (const std::vector<int64_t>& shape) { return shape.empty() ? 1 : shape.back(); }
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpResample, "resample", "<in> <out> [--filter]: common.resample / scipy.signal.resample_poly")
{
    io::ArrayDump in, out;
    std::string outPath;
    if (const int rc = openFiles ("resample", args, in, outPath); rc != kOk)
        return rc;
    std::vector<double> x;
    if (! in.getF64 ("x", x))
    {
        std::fprintf (stderr, "resample: input 'x' missing\n");
        return kError;
    }
    int64_t up, down;
    if (in.has ("up"))
    {
        up = in.scalarI64 ("up", 1);
        down = in.scalarI64 ("down", 1);
    }
    else
    {
        const int64_t srIn = in.scalarI64 ("sr_in", 0), srOut = in.scalarI64 ("sr_out", 0);
        if (srIn <= 0 || srOut <= 0)
        {
            std::fprintf (stderr, "resample: need sr_in / sr_out or up / down\n");
            return kError;
        }
        up = srOut;
        down = srIn;
    }
    Stopwatch sw;
    const dsp::PolyphaseResampler rs (up, down);
    const auto y = rs.process (x.data(), (int64_t) x.size());
    const double ms = sw.ms();
    out.add ("y", y);
    out.addScalarInt ("up", rs.up());
    out.addScalarInt ("down", rs.down());
    out.addScalarInt ("half_len", rs.halfLength());
    out.addScalar ("ms", ms);
    if (parseArgs (args).has ("filter"))
        out.add ("h", rs.filter());
    return saveOutput (outPath, out) ? kOk : kError;
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpFft, "fft", "<in> <out> [--threads T]: np.fft.rfft / irfft, complex fft")
{
    io::ArrayDump in, out;
    std::string outPath;
    if (const int rc = openFiles ("fft", args, in, outPath); rc != kOk)
        return rc;
    const int64_t n = in.scalarI64 ("n", 0);
    if (n < 1)
    {
        std::fprintf (stderr, "fft: input 'n' missing\n");
        return kError;
    }
    const dsp::RealFft plan ((size_t) n);
    const size_t m = plan.spectrumSize();

    std::vector<double> x;
    std::vector<int64_t> shape;
    if (in.getF64 ("x", x, &shape))
    {
        const int64_t count = rows (shape), len = cols (shape);
        std::vector<double> re ((size_t) (count * (int64_t) m)), im (re.size());
        std::vector<dsp::Complex> spec (m);
        auto ws = plan.makeWorkspace();
        std::vector<double> frame ((size_t) n);
        Stopwatch sw;
        for (int64_t r = 0; r < count; ++r)
        {
            // np.fft.rfft (x, n): the first min (len, n) values, zero-padded
            std::fill (frame.begin(), frame.end(), 0.0);
            std::copy (x.begin() + r * len, x.begin() + r * len + std::min<int64_t> (len, n), frame.begin());
            plan.forward (frame.data(), spec.data(), ws);
            for (size_t k = 0; k < m; ++k)
            {
                re[(size_t) r * m + k] = spec[k].real();
                im[(size_t) r * m + k] = spec[k].imag();
            }
        }
        out.addScalar ("ms_fwd", sw.ms());
        out.addF64 ("re", re.data(), { count, (int64_t) m });
        out.addF64 ("im", im.data(), { count, (int64_t) m });

        const int threads = (int) parseArgs (args).getInt ("threads", 0);
        if (threads > 1)
        {
            // the same transforms on several threads, one workspace per thread, interleaved rows
            std::vector<double> re2 (re.size()), im2 (re.size());
            std::vector<std::thread> pool;
            for (int t = 0; t < threads; ++t)
                pool.emplace_back ([&, t] {
                    auto w = plan.makeWorkspace();
                    std::vector<double> fr ((size_t) n);
                    std::vector<dsp::Complex> sp (m);
                    for (int64_t r = t; r < count; r += threads)
                    {
                        std::fill (fr.begin(), fr.end(), 0.0);
                        std::copy (x.begin() + r * len, x.begin() + r * len + std::min<int64_t> (len, n), fr.begin());
                        plan.forward (fr.data(), sp.data(), w);
                        for (size_t k = 0; k < m; ++k)
                        {
                            re2[(size_t) r * m + k] = sp[k].real();
                            im2[(size_t) r * m + k] = sp[k].imag();
                        }
                    }
                });
            for (auto& th : pool)
                th.join();
            int64_t mismatch = 0;
            for (size_t i = 0; i < re.size(); ++i)
                mismatch += (re[i] != re2[i] || im[i] != im2[i]) ? 1 : 0;
            out.addScalarInt ("mt_mismatch", mismatch);
        }
    }

    std::vector<double> Xre, Xim;
    if (in.getF64 ("Xre", Xre, &shape) && in.getF64 ("Xim", Xim))
    {
        const int64_t count = rows (shape), k = cols (shape);
        std::vector<double> xi ((size_t) (count * n));
        std::vector<dsp::Complex> spec;
        Stopwatch sw;
        for (int64_t r = 0; r < count; ++r)
        {
            spec.assign ((size_t) k, {});
            for (int64_t j = 0; j < k; ++j)
                spec[(size_t) j] = dsp::Complex (Xre[(size_t) (r * k + j)], Xim[(size_t) (r * k + j)]);
            const auto v = plan.irfft (spec.data(), spec.size());
            std::copy (v.begin(), v.end(), xi.begin() + r * n);
        }
        out.addScalar ("ms_inv", sw.ms());
        out.addF64 ("xi", xi.data(), { count, n });
    }

    std::vector<double> cre, cim;
    if (in.getF64 ("cre", cre, &shape) && in.getF64 ("cim", cim))
    {
        const int64_t count = rows (shape);
        const dsp::ComplexFft cplan ((size_t) n);
        std::vector<dsp::Complex> a ((size_t) n), b ((size_t) n), scratch (cplan.scratchSize());
        std::vector<double> Fre ((size_t) (count * n)), Fim (Fre.size()), Bre (Fre.size()), Bim (Fre.size());
        for (int64_t r = 0; r < count; ++r)
        {
            for (int64_t j = 0; j < n; ++j)
                a[(size_t) j] = dsp::Complex (cre[(size_t) (r * n + j)], cim[(size_t) (r * n + j)]);
            cplan.transform (a.data(), b.data(), false, scratch.data());
            for (int64_t j = 0; j < n; ++j)
            {
                Fre[(size_t) (r * n + j)] = b[(size_t) j].real();
                Fim[(size_t) (r * n + j)] = b[(size_t) j].imag();
            }
            cplan.transform (a.data(), b.data(), true, scratch.data());
            for (int64_t j = 0; j < n; ++j)
            {
                Bre[(size_t) (r * n + j)] = b[(size_t) j].real();
                Bim[(size_t) (r * n + j)] = b[(size_t) j].imag();
            }
        }
        out.addF64 ("Fre", Fre.data(), { count, n });
        out.addF64 ("Fim", Fim.data(), { count, n });
        out.addF64 ("Bre", Bre.data(), { count, n });
        out.addF64 ("Bim", Bim.data(), { count, n });
    }
    return saveOutput (outPath, out) ? kOk : kError;
}

//==============================================================================
// numeric: inputs (all optional) and outputs
//   nsets, set<i> (float64 1-D), pcts (percent values) -> median<i>, pct<i> (one per pcts), sum<i>, mean<i>,
//       seqsum<i>, seqmean<i>, argmax<i>, argmin<i>, max<i>, min<i>, nanmean<i>, sorted<i>
//   ix, ixp, ifp [, ileft, iright]          -> interp [, interp_lr]
//   rx                                      -> r_even, r_up
//   ia, ib (int64)                          -> fdiv, fmod (Python // and %)
//   fa, fb                                  -> pfdiv, pfmod (Python float // and %)
//   sx [, sy]                               -> sinc, i0, exp, log, log2, log10, sin, cos, sqrt, atan, pow2, exp2,
//                                              pow10, hz2cents, cents2hz [, atan2 (sx, sy)] (log* / sqrt of |sx|)
//   hann_m (int64 list)                     -> hann<M>
//   lin (k, 4: start, stop, num, endpoint)  -> lin<i>
//   sos (k, 6), fx                          -> fy
//   ca, cv                                  -> conv_full, conv_same, conv_valid
//   sbins (ascending), sq                   -> ss_left, ss_right, digitize
//   mono_x (channels, n)                    -> mono
//   kw_m, kw_beta                           -> kaiser
//   fw_n, fw_cut, fw_beta                   -> firwin
NAZORI_DUMP_COMMAND (dumpNumeric, "numeric", "<in> <out>: the Numeric.h / Common.h helpers (check_infra.py)")
{
    io::ArrayDump in, out;
    std::string outPath;
    if (const int rc = openFiles ("numeric", args, in, outPath); rc != kOk)
        return rc;
    std::vector<double> v, w, u;
    std::vector<int64_t> iv, iw, shape;

    const int64_t nsets = in.scalarI64 ("nsets", 0);
    std::vector<double> pcts;
    in.getF64 ("pcts", pcts);
    for (int64_t i = 0; i < nsets; ++i)
    {
        const std::string s = std::to_string (i);
        if (! in.getF64 ("set" + s, v))
            continue;
        const size_t n = v.size();
        out.addScalar ("median" + s, dsp::npMedian (v.data(), n));
        std::vector<double> q;
        for (double p : pcts)
            q.push_back (dsp::npPercentile (v.data(), n, p));
        out.add ("pct" + s, q);
        out.addScalar ("sum" + s, dsp::npSum (v.data(), n));
        out.addScalar ("mean" + s, dsp::npMean (v.data(), n));
        out.addScalar ("seqsum" + s, dsp::sequentialSum (v.data(), n));
        out.addScalar ("seqmean" + s, dsp::sequentialMean (v.data(), n));
        out.addScalarInt ("argmax" + s, (int64_t) dsp::npArgmax (v.data(), n));
        out.addScalarInt ("argmin" + s, (int64_t) dsp::npArgmin (v.data(), n));
        out.addScalar ("max" + s, dsp::npMax (v.data(), n));
        out.addScalar ("min" + s, dsp::npMin (v.data(), n));
        out.addScalar ("nanmean" + s, dsp::npNanMean (v.data(), n));
        auto sorted = v;
        dsp::npSort (sorted.data(), n);
        out.add ("sorted" + s, sorted);
    }

    std::vector<double> xp, fp;
    if (in.getF64 ("ix", v) && in.getF64 ("ixp", xp) && in.getF64 ("ifp", fp))
    {
        std::vector<double> r (v.size());
        dsp::npInterp (v.data(), v.size(), xp.data(), fp.data(), xp.size(), r.data());
        out.add ("interp", r);
        if (in.has ("ileft"))
        {
            const double l = in.scalarF64 ("ileft", 0.0), rr = in.scalarF64 ("iright", 0.0);
            for (size_t i = 0; i < v.size(); ++i)
                r[i] = dsp::npInterp (v[i], xp.data(), fp.data(), xp.size(), l, rr);
            out.add ("interp_lr", r);
        }
    }

    if (in.getF64 ("rx", v))
    {
        std::vector<double> e (v.size()), up (v.size());
        for (size_t i = 0; i < v.size(); ++i)
        {
            e[i] = dsp::roundHalfEven (v[i]);
            up[i] = dsp::roundHalfUp (v[i]);
        }
        out.add ("r_even", e);
        out.add ("r_up", up);
    }

    if (in.getI64 ("ia", iv) && in.getI64 ("ib", iw))
    {
        std::vector<int64_t> d (iv.size()), md (iv.size());
        for (size_t i = 0; i < iv.size(); ++i)
        {
            d[i] = dsp::floorDiv (iv[i], iw[i]);
            md[i] = dsp::floorMod (iv[i], iw[i]);
        }
        out.add ("fdiv", d);
        out.add ("fmod", md);
    }

    if (in.getF64 ("fa", v) && in.getF64 ("fb", w))
    {
        std::vector<double> d (v.size()), md (v.size());
        for (size_t i = 0; i < v.size(); ++i)
        {
            d[i] = dsp::pyFloorDiv (v[i], w[i]);
            md[i] = dsp::pyMod (v[i], w[i]);
        }
        out.add ("pfdiv", d);
        out.add ("pfmod", md);
    }

    if (in.getF64 ("sx", v))
    {
        const size_t n = v.size();
        auto map = [&] (const char* name, auto fn) {
            std::vector<double> r (n);
            for (size_t i = 0; i < n; ++i)
                r[i] = fn (v[i]);
            out.add (name, r);
        };
        map ("sinc", [] (double a) { return dsp::npSinc (a); });
        map ("i0", [] (double a) { return dsp::besselI0 (a); });
        map ("exp", [] (double a) { return std::exp (a); });
        map ("log", [] (double a) { return std::log (std::fabs (a)); });
        map ("log2", [] (double a) { return std::log2 (std::fabs (a)); });
        map ("log10", [] (double a) { return std::log10 (std::fabs (a)); });
        map ("sin", [] (double a) { return std::sin (a); });
        map ("cos", [] (double a) { return std::cos (a); });
        map ("sqrt", [] (double a) { return std::sqrt (std::fabs (a)); });
        map ("atan", [] (double a) { return std::atan (a); });
        map ("pow2", [] (double a) { return std::pow (2.0, a); });
        map ("exp2", [] (double a) { return std::exp2 (a); });
        map ("pow10", [] (double a) { return std::pow (10.0, a); });
        map ("hz2cents", [] (double a) { return dsp::hzToCents (a); });
        map ("cents2hz", [] (double a) { return dsp::centsToHz (a); });
        if (in.getF64 ("sy", w) && w.size() == n)
        {
            std::vector<double> r (n);
            for (size_t i = 0; i < n; ++i)
                r[i] = std::atan2 (v[i], w[i]);
            out.add ("atan2", r);
        }
    }

    if (in.getI64 ("hann_m", iv))
        for (auto M : iv)
            out.add ("hann" + std::to_string (M), dsp::npHanning (M));

    if (in.getF64 ("lin", v, &shape) && shape.size() == 2 && shape[1] == 4)
        for (int64_t i = 0; i < shape[0]; ++i)
        {
            const double* r = v.data() + i * 4;
            out.add ("lin" + std::to_string (i), dsp::npLinspace (r[0], r[1], (int64_t) r[2], r[3] != 0.0));
        }

    if (in.getF64 ("sos", v, &shape) && shape.size() == 2 && shape[1] == 6 && in.getF64 ("fx", w))
    {
        std::vector<double> y (w.size());
        dsp::sosfilt (reinterpret_cast<const double (*)[6]> (v.data()), (size_t) shape[0], w.data(), y.data(), w.size());
        out.add ("fy", y);
    }

    if (in.getF64 ("ca", v) && in.getF64 ("cv", w))
    {
        out.add ("conv_full", dsp::npConvolve (v.data(), v.size(), w.data(), w.size(), dsp::ConvolveMode::full));
        out.add ("conv_same", dsp::npConvolve (v.data(), v.size(), w.data(), w.size(), dsp::ConvolveMode::same));
        out.add ("conv_valid", dsp::npConvolve (v.data(), v.size(), w.data(), w.size(), dsp::ConvolveMode::valid));
    }

    if (in.getF64 ("sbins", v) && in.getF64 ("sq", w))
    {
        std::vector<int64_t> l (w.size()), r (w.size()), d (w.size());
        for (size_t i = 0; i < w.size(); ++i)
        {
            l[i] = (int64_t) dsp::searchSortedLeft (v.data(), v.size(), w[i]);
            r[i] = (int64_t) dsp::searchSortedRight (v.data(), v.size(), w[i]);
            d[i] = (int64_t) dsp::npDigitize (w[i], v.data(), v.size());
        }
        out.add ("ss_left", l);
        out.add ("ss_right", r);
        out.add ("digitize", d);
    }

    if (in.getF64 ("mono_x", v, &shape) && shape.size() == 2)
    {
        std::vector<const double*> ch;
        for (int64_t c = 0; c < shape[0]; ++c)
            ch.push_back (v.data() + c * shape[1]);
        out.add ("mono", dsp::monoMix (ch.data(), (int) shape[0], shape[1]));
    }

    if (in.has ("kw_m"))
        out.add ("kaiser", dsp::kaiserWindow (in.scalarI64 ("kw_m", 0), in.scalarF64 ("kw_beta", 0.0)));
    if (in.has ("fw_n"))
        out.add ("firwin", dsp::firwinKaiserLowpass (in.scalarI64 ("fw_n", 1), in.scalarF64 ("fw_cut", 0.5),
                                                     in.scalarF64 ("fw_beta", 5.0)));
    return saveOutput (outPath, out) ? kOk : kError;
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpIo, "dumpio", "<in> <out>: array dump round trip (inputs back + cpp_* arrays)")
{
    io::ArrayDump in;
    std::string outPath;
    if (const int rc = openFiles ("dumpio", args, in, outPath); rc != kOk)
        return rc;
    io::ArrayDump out = in;
    const double kNan = std::numeric_limits<double>::quiet_NaN(), kInf = std::numeric_limits<double>::infinity();
    const double f64[] = { 0.5, -1.25, kNan, kInf, -kInf, -0.0, 1e-310, 1.7976931348623157e308 };
    const int64_t i64[] = { 0, -1, 1, std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max() };
    const uint8_t u8[] = { 0, 1, 127, 128, 255 };
    const float f32[] = { 0.1f, -2.5f, 3.4028235e38f };
    const int32_t i32[] = { -2147483647 - 1, 0, 2147483647 };
    const int8_t i8[] = { -128, -1, 0, 3, 127 };
    const uint8_t b[] = { 1, 0, 7, 0 };
    const double m23[] = { 1, 2, 3, 4, 5, 6 };
    out.addF64 ("cpp_f64", f64, { 8 });
    out.addI64 ("cpp_i64", i64, { 5 });
    out.addU8 ("cpp_u8", u8, { 5 });
    out.addF32 ("cpp_f32", f32, { 3 });
    out.addI32 ("cpp_i32", i32, { 3 });
    out.addI8 ("cpp_i8", i8, { 5 });
    out.addBool ("cpp_bool", b, { 4 });
    out.addString ("cpp_str", "Nazori 나조리 \xe3\x81\xaa\xe3\x81\x9e\xe3\x82\x8a");
    out.addScalar ("cpp_scalar", 2.75);
    out.addScalarInt ("cpp_scalar_i", -42);
    out.addF64 ("cpp_2d", m23, { 2, 3 });
    out.addF64 ("cpp_empty", nullptr, { 0 });
    out.addScalarInt ("n_in", (int64_t) in.arrays().size());
    return saveOutput (outPath, out) ? kOk : kError;
}
