// makeReferenceMoves (core/Engine.h): the final plans of the reference's events as one curve over the reference take.
#include "../Engine.h"

#include <algorithm>
#include <cmath>

namespace nazori
{

std::shared_ptr<const ReferenceMoves> makeReferenceMoves (const std::vector<EditedReference>& events, double seconds)
{
    constexpr double kStep = 0.001, kSlowest = 0.02;       // s; the time map never runs slower than this
    if (! (seconds > 0.0) || ! std::isfinite (seconds) || seconds > kMaxEngineTakeSeconds)
        return nullptr;
    bool moved = false, gains = false;
    for (const auto& e : events)
    {
        if (e.plan == nullptr || e.plan->outTime.empty() || e.plan->shiftCents.size() != e.plan->outTime.size()
            || ! (e.plan->step > 0.0) || ! std::isfinite (e.start))
            continue;
        moved = moved || ! e.plan->isIdentity();
        gains = gains || (e.gain && ! e.plan->gainLin.empty());
    }
    if (! moved)
        return nullptr;
    auto out = std::make_shared<ReferenceMoves>();
    out->step = kStep;
    const auto n = (size_t) std::floor (seconds / kStep + 1e-9) + 1;
    out->move.assign (n, 0.0);
    out->cents.assign (n, 0.0);
    if (gains)
        out->gain.assign (n, 1.0);
    for (const auto& e : events)
    {
        if (e.plan == nullptr || e.plan->outTime.empty() || e.plan->shiftCents.size() != e.plan->outTime.size()
            || ! (e.plan->step > 0.0) || ! std::isfinite (e.start))
            continue;
        const Plan& p = *e.plan;
        const size_t N = p.outTime.size();
        const bool g = e.gain && p.gainLin.size() == N;
        const double last = (double) (N - 1) * p.step;
        const auto j0 = (size_t) std::min ((double) n, std::max (0.0, std::ceil (e.start / kStep - 1e-9)));
        for (size_t j = j0; j < n; ++j)
        {
            const double t = (double) j * kStep - e.start;
            if (t > last + 1e-9)
                break;
            const double at = std::min ((double) (N - 1), std::max (0.0, t / p.step));
            const auto k = (size_t) at;
            const size_t k1 = std::min (N - 1, k + 1);
            const double w = at - (double) k;
            auto lerp = [&] (const std::vector<double>& v) { return v[k] == v[k1] ? v[k] : v[k] * (1.0 - w) + v[k1] * w; };
            const double a = p.outTime[k] - (double) k * p.step, b = p.outTime[k1] - (double) k1 * p.step;
            out->move[j] = a == b ? a : a * (1.0 - w) + b * w;
            out->cents[j] = lerp (p.shiftCents);
            if (gains)
                out->gain[j] = g ? lerp (p.gainLin) : 1.0;
        }
    }
    // where one event ends later than it did and the next has not moved, the map would run backwards: the next one's start
    // follows until it is caught up with
    for (size_t j = 1; j < n; ++j)
        out->move[j] = std::max (out->move[j], out->move[j - 1] - (1.0 - kSlowest) * kStep);
    return out;
}

} // namespace nazori
