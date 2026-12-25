// The Soens & Verhelst baseline map of align.py (_map_soens) and its input, the wanted displacement per frame
// (_phrase_displacement). The map of the elastic method is in TimeMap.cpp. Each function names its Python twin.
#include "AlignInternal.h"

#include "../dsp/Common.h"
#include "../dsp/Numeric.h"

#include <algorithm>

namespace nazori::aligner::detail
{

std::vector<double> phraseDisplacement (const std::vector<double>& path, const std::vector<uint8_t>& evid,
                                        const std::vector<PhraseInfo>& phrases)
{
    // mirrors align._phrase_displacement
    std::vector<double> out (path.size(), kNaN), xp, fp;
    for (const auto& p : phrases)
    {
        if (p.rigidMove)
        {
            std::fill (out.begin() + p.a, out.begin() + p.b, p.shiftNb);
            continue;
        }
        xp.clear();
        fp.clear();
        for (int64_t k = p.a; k < p.b; ++k)
            if (evid[(size_t) k])
            {
                xp.push_back ((double) k);
                fp.push_back (path[(size_t) k]);
            }
        for (int64_t k = p.a; k < p.b; ++k)
            out[(size_t) k] = dsp::npInterp ((double) k, xp.data(), fp.data(), xp.size());
    }
    return out;
}

bool mapSoens (const std::vector<double>& dstar, const std::vector<PhraseInfo>& phrases, int64_t nGrid, double hf,
               const AlignConfig& cfg, std::vector<double>& tau, int64_t& fixes)
{
    // mirrors align._map_soens
    const double dt = kMapStepS;
    const int64_t R = gridRatio (hf);
    const double L = 0.5 * cfg.soensWindowS;
    const double beta = cfg.soensBeta;
    fixes = 0;
    struct Seg
    {
        int64_t ga, gb;
        std::vector<double> v;
        double r;
    };
    std::vector<Seg> segs;
    std::vector<double> tt, dd, sm;
    for (const auto& p : phrases)
    {
        tt.clear();
        dd.clear();
        for (int64_t k = p.a; k < p.b; ++k)
            if (std::isfinite (dstar[(size_t) k]))
            {
                tt.push_back ((double) k * hf);
                dd.push_back (dstar[(size_t) k]);
            }
        if (tt.size() < 2)
            continue;
        sm.resize (tt.size());
        tricube (tt.data(), dd.data(), tt.size(), L, sm.data());
        const int64_t ga = std::max<int64_t> (p.a * R - R / 2, 0);                  // ceil ((a - 0.5) * R)
        const int64_t gb = std::min<int64_t> (p.b * R - (R + 1) / 2, nGrid - 1);    // floor ((b - 0.5) * R)
        if (gb <= ga)
            continue;
        Seg s;
        s.ga = ga;
        s.gb = gb;
        s.v.resize ((size_t) (gb - ga + 1));
        for (int64_t g = ga; g <= gb; ++g)
        {
            const double gt = (double) g * dt;
            s.v[(size_t) (g - ga)] = gt + dsp::npInterp (gt, tt.data(), sm.data(), tt.size());
        }
        const double T = (double) gb * dt - (double) ga * dt;
        double r = T > 0.0 ? (s.v.back() - s.v.front()) / T : 1.0;
        s.r = npClip (r, 0.25, 4.0);
        segs.push_back (std::move (s));
    }
    if (segs.empty())
        return false;
    const int64_t nc = nGrid - 1;
    std::vector<double> target ((size_t) nGrid, kNaN);
    std::vector<double> lo ((size_t) std::max<int64_t> (nc, 1), cfg.silenceSlopeMin);
    std::vector<double> hi ((size_t) std::max<int64_t> (nc, 1), cfg.silenceSlopeMax);
    for (const auto& s : segs)
    {
        for (int64_t g = s.ga; g <= s.gb; ++g)
            target[(size_t) g] = s.v[(size_t) (g - s.ga)];
        for (int64_t g = s.ga; g < s.gb; ++g)
        {
            lo[(size_t) g] = s.r / beta;
            hi[(size_t) g] = s.r * beta;
        }
    }
    for (size_t q = 0; q + 1 < segs.size(); ++q)
    {
        const int64_t b1 = segs[q].gb, a2 = segs[q + 1].ga;
        if (a2 > b1 + 1)                                   // silence between phrases: linear
        {
            const std::vector<double> lin = dsp::npLinspace (target[(size_t) b1], target[(size_t) a2], a2 - b1 + 1);
            for (int64_t g = b1; g <= a2; ++g)
                target[(size_t) g] = lin[(size_t) (g - b1)];
        }
    }
    const int64_t g0 = segs.front().ga, g1 = segs.back().gb;
    tau = clampFwdBwd (target, lo.data(), hi.data(), dt, g0, g1);
    const double t0 = tau[(size_t) g0], t1 = tau[(size_t) g1];
    for (int64_t g = 0; g < g0; ++g)
        tau[(size_t) g] = t0 + (double) (g - g0) * dt;
    for (int64_t g = g1 + 1; g < nGrid; ++g)
        tau[(size_t) g] = t1 + (double) (g - g1) * dt;
    // final guard: strictly increasing (should not trigger; counted)
    const double mins = cfg.silenceSlopeMin * dt;
    for (int64_t k = 1; k < nGrid; ++k)
        if (! (tau[(size_t) k] >= tau[(size_t) k - 1] + mins * (1.0 - 1e-9)))
        {
            tau[(size_t) k] = tau[(size_t) k - 1] + mins;
            ++fixes;
        }
    return true;
}

} // namespace nazori::aligner::detail
