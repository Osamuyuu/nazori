// Encodings of the note editor's edits (see EditCodec.h) and the data-model operations of EditTypes.h
// (edit.NoteEdit.without, edit.TakeEdits.canonical / encode / hash / automatic_part / shifted).
#include "EditCodec.h"

#include "../dsp/Common.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <new>

namespace nazori::edit
{

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

    //==========================================================================
    // XXH64 primes
    constexpr uint64_t kP1 = 0x9E3779B185EBCA87ULL, kP2 = 0xC2B2AE3D27D4EB4FULL, kP3 = 0x165667B19E3779F9ULL,
                       kP4 = 0x85EBCA77C2B2AE63ULL, kP5 = 0x27D4EB2F165667C5ULL;

    inline uint64_t rotl (uint64_t x, int r) noexcept { return (x << r) | (x >> (64 - r)); }
    inline uint64_t xxRound (uint64_t acc, uint64_t v) noexcept
    {
        acc += v * kP2;
        return rotl (acc, 31) * kP1;
    }
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    constexpr bool kLittleEndian = false;
#else
    constexpr bool kLittleEndian = true;     // MSVC (x86, x64, ARM64) and every other target built here
#endif
    /** little-endian reads (a plain load on a little-endian host) */
    inline uint64_t read64 (const uint8_t* p) noexcept
    {
        uint64_t v = 0;
        if constexpr (kLittleEndian)
        {
            std::memcpy (&v, p, 8);
        }
        else
        {
            for (int i = 7; i >= 0; --i)
                v = (v << 8) | p[i];
        }
        return v;
    }
    inline uint32_t read32 (const uint8_t* p) noexcept
    {
        uint32_t v = 0;
        if constexpr (kLittleEndian)
            std::memcpy (&v, p, 4);
        else
            v = (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
        return v;
    }

    //==========================================================================
    // the properties in bit order (edit.PROP_FIELDS): bit, JSON name of the property, JSON name of its value field
    struct PropInfo
    {
        uint32_t bit;
        const char* name;     // PROP_BITS key ("set" entries)
        const char* field;    // attribute / JSON key of the value (nullptr for the flags mute, macroPitch)
    };
    constexpr PropInfo kProps[NoteProp::kCount] = {
        { NoteProp::centre, "centre", "centre" },
        { NoteProp::drift, "drift", "drift_pct" },
        { NoteProp::vibrato, "vibrato", "vibrato_pct" },
        { NoteProp::onsetOut, "onsetOut", "onset_out" },
        { NoteProp::endOut, "endOut", "end_out" },
        { NoteProp::timingStrength, "timingStrength", "timing_strength" },
        { NoteProp::pitchStrength, "pitchStrength", "pitch_strength" },
        { NoteProp::detail, "detail", "detail" },
        { NoteProp::transitionIn, "transitionIn", "transition_in" },
        { NoteProp::attack, "attack", "attack" },
        { NoteProp::gain, "gain", "gain_db" },
        { NoteProp::formant, "formant", "formant_cents" },
        { NoteProp::mute, "mute", nullptr },
        { NoteProp::macroPitch, "macroPitch", nullptr },
    };
    const char* const kKindNames[4] = { "split", "merge", "makeHard", "makeSoft" };   // BOUNDARY_KINDS

    /** A total order of doubles for the canonical sorts: ascending, NaN last (Python's order of finite values; its
        order with NaN keys is undefined). */
    inline bool lessD (double a, double b) noexcept { return a < b || (! std::isnan (a) && std::isnan (b)); }
    /** -1 / 0 / 1 in that order. */
    inline int cmpD (double a, double b) noexcept { return lessD (a, b) ? -1 : (lessD (b, a) ? 1 : 0); }

    /** Python max (a, b) of two floats: a unless b compares larger. */
    inline double pyMax (double a, double b) noexcept { return (b > a) ? b : a; }

    //==========================================================================
    // little-endian writer
    struct Writer
    {
        std::vector<uint8_t>& out;
        void u8 (uint8_t v) { out.push_back (v); }
        void u16 (uint16_t v)
        {
            out.push_back ((uint8_t) v);
            out.push_back ((uint8_t) (v >> 8));
        }
        void u32 (uint32_t v)
        {
            for (int i = 0; i < 4; ++i)
                out.push_back ((uint8_t) (v >> (8 * i)));
        }
        void u64 (uint64_t v)
        {
            for (int i = 0; i < 8; ++i)
                out.push_back ((uint8_t) (v >> (8 * i)));
        }
        /** edit._f64: struct.pack ("<d", float (x) + 0.0): -0.0 written as 0.0. */
        void f64 (double x)
        {
            if (x == 0.0)
                x = 0.0;
            uint64_t b;
            std::memcpy (&b, &x, 8);
            u64 (b);
        }
    };

    /** Size of the canonical encoding of these (already canonical) edits. */
    size_t encodedSize (const TakeEdits& c) noexcept
    {
        size_t n = 4;
        for (const NoteEdit& e : c.notes)
        {
            n += 8 * 3 + 4;
            for (const PropInfo& p : kProps)
                if (e.set & p.bit)
                    n += 8;
            n += 2 + 16 * std::min (e.timeHandles.size(), kMaxTimeHandles);
        }
        n += 4 + 9 * c.boundaries.size();
        n += 4 + 16 * c.protectedAreas.size();
        return n;
    }

    void encodeCanonical (const TakeEdits& c, std::vector<uint8_t>& out)
    {
        Writer w { out };
        w.u32 ((uint32_t) c.notes.size());
        for (const NoteEdit& e : c.notes)
        {
            w.f64 (e.t0);
            w.f64 (e.t1);
            w.f64 (e.centreWhenEdited);
            w.u32 (e.set & NoteProp::kAll);
            for (const PropInfo& p : kProps)
            {
                if (! (e.set & p.bit))
                    continue;
                const double* f = e.field (p.bit);
                w.f64 (f != nullptr ? *f : 1.0);                 // mute: 1.0
            }
            const size_t h = std::min (e.timeHandles.size(), kMaxTimeHandles);
            w.u16 ((uint16_t) h);
            for (size_t i = 0; i < h; ++i)
            {
                w.f64 (e.timeHandles[i].first);
                w.f64 (e.timeHandles[i].second);
            }
        }
        w.u32 ((uint32_t) c.boundaries.size());
        for (const BoundaryEdit& b : c.boundaries)
        {
            w.u8 ((uint8_t) b.kind);
            w.f64 (b.t);
        }
        w.u32 ((uint32_t) c.protectedAreas.size());
        for (const ProtectedArea& a : c.protectedAreas)
        {
            w.f64 (a.t0);
            w.f64 (a.t1);
        }
    }
}

//==============================================================================
uint64_t xxh64 (const uint8_t* p, size_t n, uint64_t seed) noexcept
{
    const uint8_t* const end = p + n;
    uint64_t h;
    if (n >= 32)
    {
        uint64_t v1 = seed + kP1 + kP2, v2 = seed + kP2, v3 = seed, v4 = seed - kP1;
        const uint8_t* const limit = end - 32;
        do
        {
            v1 = xxRound (v1, read64 (p));
            v2 = xxRound (v2, read64 (p + 8));
            v3 = xxRound (v3, read64 (p + 16));
            v4 = xxRound (v4, read64 (p + 24));
            p += 32;
        } while (p <= limit);
        h = rotl (v1, 1) + rotl (v2, 7) + rotl (v3, 12) + rotl (v4, 18);
        for (uint64_t v : { v1, v2, v3, v4 })
        {
            h ^= xxRound (0, v);
            h = h * kP1 + kP4;
        }
    }
    else
    {
        h = seed + kP5;
    }
    h += (uint64_t) n;
    while (p + 8 <= end)
    {
        h ^= xxRound (0, read64 (p));
        h = rotl (h, 27) * kP1 + kP4;
        p += 8;
    }
    if (p + 4 <= end)
    {
        h ^= (uint64_t) read32 (p) * kP1;
        h = rotl (h, 23) * kP2 + kP3;
        p += 4;
    }
    while (p < end)
    {
        h ^= (uint64_t) (*p) * kP5;
        h = rotl (h, 11) * kP1;
        ++p;
    }
    h ^= h >> 33;
    h *= kP2;
    h ^= h >> 29;
    h *= kP3;
    h ^= h >> 32;
    return h;
}

//==============================================================================
// NoteEdit

double* NoteEdit::field (uint32_t bit) noexcept
{
    switch (bit)
    {
        case NoteProp::centre: return &centre;
        case NoteProp::drift: return &driftPct;
        case NoteProp::vibrato: return &vibratoPct;
        case NoteProp::onsetOut: return &onsetOut;
        case NoteProp::endOut: return &endOut;
        case NoteProp::timingStrength: return &timingStrength;
        case NoteProp::pitchStrength: return &pitchStrength;
        case NoteProp::detail: return &detail;
        case NoteProp::transitionIn: return &transitionIn;
        case NoteProp::attack: return &attack;
        case NoteProp::gain: return &gainDb;
        case NoteProp::formant: return &formantCents;
        default: return nullptr;
    }
}

const double* NoteEdit::field (uint32_t bit) const noexcept
{
    return const_cast<NoteEdit*> (this)->field (bit);
}

// mirrors edit.NoteEdit.without
NoteEdit NoteEdit::without (uint32_t bits) const
{
    NoteEdit e = *this;
    const NoteEdit d;
    for (const PropInfo& p : kProps)
    {
        if (! (bits & p.bit))
            continue;
        e.set &= ~p.bit;
        if (double* f = e.field (p.bit))
            *f = *d.field (p.bit);
    }
    return e;
}

//==============================================================================
// TakeEdits

// mirrors edit.TakeEdits.canonical
TakeEdits TakeEdits::canonical() const
{
    TakeEdits c;
    c.notes = notes;
    for (NoteEdit& e : c.notes)
        std::stable_sort (e.timeHandles.begin(), e.timeHandles.end(),
                          [] (const std::pair<double, double>& a, const std::pair<double, double>& b)
                          {
                              const int x = cmpD (a.first, b.first);
                              return x != 0 ? x < 0 : lessD (a.second, b.second);
                          });
    std::stable_sort (c.notes.begin(), c.notes.end(), [] (const NoteEdit& a, const NoteEdit& b)
    {
        int x = cmpD (a.t0, b.t0);
        if (x == 0)
            x = cmpD (a.t1, b.t1);
        if (x == 0)
            x = cmpD (a.centreWhenEdited, b.centreWhenEdited);
        if (x == 0)
            return a.set < b.set;
        return x < 0;
    });
    c.boundaries = boundaries;
    std::stable_sort (c.boundaries.begin(), c.boundaries.end(), [] (const BoundaryEdit& a, const BoundaryEdit& b)
    {
        const int x = cmpD (a.t, b.t);
        return x != 0 ? x < 0 : (int) a.kind < (int) b.kind;
    });
    std::vector<ProtectedArea> ar;
    for (const ProtectedArea& a : protectedAreas)
        if (a.t1 > a.t0)
            ar.push_back (a);
    std::stable_sort (ar.begin(), ar.end(), [] (const ProtectedArea& a, const ProtectedArea& b)
    {
        const int x = cmpD (a.t0, b.t0);
        return x != 0 ? x < 0 : lessD (a.t1, b.t1);
    });
    for (const ProtectedArea& a : ar)
    {
        if (! c.protectedAreas.empty() && a.t0 <= c.protectedAreas.back().t1)
            c.protectedAreas.back().t1 = pyMax (c.protectedAreas.back().t1, a.t1);
        else
            c.protectedAreas.push_back (a);
    }
    return c;
}

// mirrors edit.TakeEdits.encode
std::vector<uint8_t> TakeEdits::encode() const
{
    const TakeEdits c = canonical();
    std::vector<uint8_t> out;
    out.reserve (encodedSize (c));
    encodeCanonical (c, out);
    return out;
}

// mirrors edit.TakeEdits.hash
uint64_t TakeEdits::hash() const noexcept
{
    if (empty())
        return 0;
    try
    {
        const std::vector<uint8_t> b = encode();
        const uint64_t h = xxh64 (b.data(), b.size(), kEditsHashSeed);
        return h != 0 ? h : 1;
    }
    catch (...)
    {
        // no memory for the encoding: chain the fields in their stored order (allocation-free, content-dependent)
        uint64_t h = kEditsHashSeed;
        auto mix = [&h] (double x)
        {
            if (x == 0.0)
                x = 0.0;
            uint8_t b[8];
            std::memcpy (b, &x, 8);
            h = xxh64 (b, 8, h);
        };
        for (const NoteEdit& e : notes)
        {
            mix (e.t0);
            mix (e.t1);
            mix (e.centreWhenEdited);
            mix ((double) e.set);
            for (const PropInfo& p : kProps)
                if (e.set & p.bit)
                    mix (e.field (p.bit) != nullptr ? *e.field (p.bit) : 1.0);
            for (const auto& th : e.timeHandles)
            {
                mix (th.first);
                mix (th.second);
            }
        }
        for (const BoundaryEdit& b : boundaries)
        {
            mix ((double) b.kind);
            mix (b.t);
        }
        for (const ProtectedArea& a : protectedAreas)
        {
            mix (a.t0);
            mix (a.t1);
        }
        return h != 0 ? h : 1;
    }
}

// mirrors edit.TakeEdits.automatic_part
TakeEdits TakeEdits::automaticPart() const
{
    TakeEdits a;
    for (const NoteEdit& e : notes)
    {
        if (! (e.set & NoteProp::kStrengths))
            continue;
        NoteEdit k;
        k.t0 = e.t0;
        k.t1 = e.t1;
        k.centreWhenEdited = e.centreWhenEdited;
        k.set = e.set & NoteProp::kStrengths;
        k.timingStrength = e.timingStrength;
        k.pitchStrength = e.pitchStrength;
        k.detail = e.detail;
        a.notes.push_back (std::move (k));
    }
    a.boundaries = boundaries;
    a.protectedAreas = protectedAreas;
    return a.canonical();
}

namespace
{
    // mirrors edit._on_f0_grid: t, exactly on the pitch track's grid where it is on it but for rounding. Every second
    // frame lies half way between two points of the time map: a last bit there would choose the point.
    double onF0Grid (double t) noexcept
    {
        const double g = std::floor (t / dsp::kF0HopS + 0.5) * dsp::kF0HopS;
        return std::fabs (g - t) < 1e-9 ? g : t;
    }
}

// mirrors edit.TakeEdits.shifted
TakeEdits TakeEdits::shifted (double dt) const
{
    const auto at = [dt] (double t) { return onF0Grid (t + dt); };
    TakeEdits s;
    s.notes.reserve (notes.size());
    for (const NoteEdit& e : notes)
    {
        NoteEdit x = e;
        x.t0 = at (e.t0);
        x.t1 = at (e.t1);
        for (auto& th : x.timeHandles)
        {
            th.first = at (th.first);
            th.second = th.second + dt;
        }
        if (e.has (NoteProp::onsetOut))
            x.onsetOut = e.onsetOut + dt;
        if (e.has (NoteProp::endOut))
            x.endOut = e.endOut + dt;
        s.notes.push_back (std::move (x));
    }
    for (const BoundaryEdit& b : boundaries)
        s.boundaries.push_back ({ at (b.t), b.kind });
    for (const ProtectedArea& a : protectedAreas)
        s.protectedAreas.push_back ({ at (a.t0), at (a.t1) });
    return s;
}

bool TakeEdits::operator== (const TakeEdits& o) const noexcept
{
    auto same = [] (double a, double b) { return std::memcmp (&a, &b, sizeof (double)) == 0; };
    if (notes.size() != o.notes.size() || boundaries.size() != o.boundaries.size()
        || protectedAreas.size() != o.protectedAreas.size())
        return false;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const NoteEdit& a = notes[i];
        const NoteEdit& b = o.notes[i];
        if (! (same (a.t0, b.t0) && same (a.t1, b.t1) && same (a.centreWhenEdited, b.centreWhenEdited) && a.set == b.set
               && a.timeHandles.size() == b.timeHandles.size()))
            return false;
        for (const PropInfo& p : kProps)
            if (p.field != nullptr && ! same (*a.field (p.bit), *b.field (p.bit)))
                return false;
        for (size_t h = 0; h < a.timeHandles.size(); ++h)
            if (! (same (a.timeHandles[h].first, b.timeHandles[h].first)
                   && same (a.timeHandles[h].second, b.timeHandles[h].second)))
                return false;
    }
    for (size_t i = 0; i < boundaries.size(); ++i)
        if (! (same (boundaries[i].t, o.boundaries[i].t) && boundaries[i].kind == o.boundaries[i].kind))
            return false;
    for (size_t i = 0; i < protectedAreas.size(); ++i)
        if (! (same (protectedAreas[i].t0, o.protectedAreas[i].t0) && same (protectedAreas[i].t1, o.protectedAreas[i].t1)))
            return false;
    return true;
}

//==============================================================================
// AutomaticLayers

size_t AutomaticLayers::memoryBytes() const noexcept
{
    auto d = [] (const std::vector<double>& v) { return v.capacity() * sizeof (double); };
    auto b = [] (const auto& v) { return v.capacity() * sizeof (v[0]); };
    return d (gFull) + d (slow) + d (fast) + d (wp) + d (c) + d (r) + b (rigid) + b (ok) + b (voicedT)
         + d (lo) + d (hi) + b (rigidStep) + b (stepClass) + d (energy) + b (classes) + sizeof (AutomaticLayers);
}

bool AutomaticLayers::consistent() const noexcept
{
    const size_t m = n > 0 ? n - 1 : 0;
    for (const auto* v : { &gFull, &slow, &fast, &wp, &c, &r })
        if (v->size() != n)
            return false;
    for (const auto* v : { &rigid, &ok, &voicedT })
        if (v->size() != n)
            return false;
    if (lo.size() != m || hi.size() != m || rigidStep.size() != m || stepClass.size() != m)
        return false;
    if (energy.size() != classes.size())
        return false;
    return n > 0 && step > 0.0 && std::isfinite (step) && featHop > 0.0 && std::isfinite (featHop);
}

//==============================================================================
const char* checkEdits (const TakeEdits& e, uint32_t knownBits) noexcept
{
    if (e.notes.size() > kMaxNoteEdits)
        return "more than 65,536 note edits";
    if (e.boundaries.size() > kMaxBoundaryEdits)
        return "more than 65,536 boundary edits";
    if (e.protectedAreas.size() > kMaxProtectedAreas)
        return "more than 65,536 protected areas";
    for (const NoteEdit& n : e.notes)
    {
        if (! (std::isfinite (n.t0) && std::isfinite (n.t1) && std::isfinite (n.centreWhenEdited)))
            return "a note edit's span or centre is not finite";
        if (n.set & ~knownBits)
            return "a note edit has an unknown property bit";
        for (const PropInfo& p : kProps)
            if ((n.set & p.bit) && p.field != nullptr && ! std::isfinite (*n.field (p.bit)))
                return "a note edit's value is not finite";
        if (n.timeHandles.size() > kMaxTimeHandles)
            return "more than 65,535 time handles on one note";
        for (const auto& th : n.timeHandles)
            if (! (std::isfinite (th.first) && std::isfinite (th.second)))
                return "a time handle is not finite";
    }
    for (const BoundaryEdit& b : e.boundaries)
    {
        if (! std::isfinite (b.t))
            return "a boundary edit's time is not finite";
        if ((int) b.kind > 3)
            return "a boundary edit has an unknown kind";
    }
    for (const ProtectedArea& a : e.protectedAreas)
        if (! (std::isfinite (a.t0) && std::isfinite (a.t1)))
            return "a protected area is not finite";
    return nullptr;
}

//==============================================================================
// JSON

namespace
{
    /** json.dumps of a float: repr, or NaN / Infinity / -Infinity. */
    std::string jsonFloat (double x)
    {
        if (std::isnan (x))
            return "NaN";
        if (std::isinf (x))
            return x > 0 ? "Infinity" : "-Infinity";
        return planner::pythonFloatRepr (x);
    }

    /** A JSON value (the subset json.loads produces). */
    struct JVal
    {
        enum class T : uint8_t { null, boolean, number, string, array, object } t = T::null;
        bool b = false;
        double num = 0.0;
        std::string str;
        std::vector<JVal> arr;
        std::vector<std::pair<std::string, JVal>> obj;

        /** The value of key (the last occurrence, as Python's dict), or nullptr. */
        const JVal* get (const char* key) const noexcept
        {
            for (size_t i = obj.size(); i-- > 0;)
                if (obj[i].first == key)
                    return &obj[i].second;
            return nullptr;
        }
    };

    class JParser
    {
    public:
        JParser (const std::string& s) : s_ (s) {}

        bool parse (JVal& out, std::string& err)
        {
            skip();
            if (! value (out, 0))
            {
                err = err_.empty() ? "invalid JSON" : err_;
                return false;
            }
            skip();
            if (i_ != s_.size())
            {
                err = "extra data after the JSON value";
                return false;
            }
            return true;
        }

    private:
        const std::string& s_;
        size_t i_ = 0;
        std::string err_;

        void skip() noexcept
        {
            while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r'))
                ++i_;
        }
        bool fail (const char* m)
        {
            if (err_.empty())
                err_ = m;
            return false;
        }
        bool lit (const char* w) noexcept
        {
            const size_t n = std::strlen (w);
            if (s_.compare (i_, n, w) == 0)
            {
                i_ += n;
                return true;
            }
            return false;
        }
        bool value (JVal& v, int depth)
        {
            if (depth > 64)
                return fail ("JSON nested too deeply");
            if (i_ >= s_.size())
                return fail ("unexpected end of JSON");
            const char ch = s_[i_];
            if (ch == '{')
                return object (v, depth);
            if (ch == '[')
                return array (v, depth);
            if (ch == '"')
            {
                v.t = JVal::T::string;
                return string (v.str);
            }
            if (lit ("true")) { v.t = JVal::T::boolean; v.b = true; return true; }
            if (lit ("false")) { v.t = JVal::T::boolean; v.b = false; return true; }
            if (lit ("null")) { v.t = JVal::T::null; return true; }
            if (lit ("NaN")) { v.t = JVal::T::number; v.num = kNaN; return true; }
            if (lit ("Infinity")) { v.t = JVal::T::number; v.num = std::numeric_limits<double>::infinity(); return true; }
            if (lit ("-Infinity")) { v.t = JVal::T::number; v.num = -std::numeric_limits<double>::infinity(); return true; }
            return number (v);
        }
        bool number (JVal& v)
        {
            // JSON grammar: -? (0 | [1-9][0-9]*) (. [0-9]+)? ([eE] [+-]? [0-9]+)?
            const size_t start = i_;
            size_t j = i_;
            auto digit = [&] (size_t k) { return k < s_.size() && s_[k] >= '0' && s_[k] <= '9'; };
            if (j < s_.size() && s_[j] == '-')
                ++j;
            if (! digit (j))
                return fail ("invalid JSON value");
            if (s_[j] == '0')
                ++j;
            else
                while (digit (j))
                    ++j;
            if (j < s_.size() && s_[j] == '.')
            {
                ++j;
                if (! digit (j))
                    return fail ("invalid JSON number");
                while (digit (j))
                    ++j;
            }
            if (j < s_.size() && (s_[j] == 'e' || s_[j] == 'E'))
            {
                ++j;
                if (j < s_.size() && (s_[j] == '+' || s_[j] == '-'))
                    ++j;
                if (! digit (j))
                    return fail ("invalid JSON number");
                while (digit (j))
                    ++j;
            }
            double x = 0.0;
            const char* b = s_.data() + start;
            const auto res = std::from_chars (b, s_.data() + j, x);   // correctly rounded, as Python's float ()
            if (res.ec == std::errc::result_out_of_range)
            {
                // from_chars refuses overflow / underflow; Python gives +-inf / 0 (or a subnormal)
                x = std::strtod (std::string (b, s_.data() + j).c_str(), nullptr);
            }
            else if (res.ec != std::errc() || res.ptr != s_.data() + j)
                return fail ("invalid JSON number");
            v.t = JVal::T::number;
            v.num = x;
            i_ = j;
            return true;
        }
        bool string (std::string& out)
        {
            ++i_;   // the opening quote
            out.clear();
            while (i_ < s_.size())
            {
                const unsigned char ch = (unsigned char) s_[i_++];
                if (ch == '"')
                    return true;
                if (ch < 0x20)
                    return fail ("control character in a JSON string");
                if (ch != '\\')
                {
                    out += (char) ch;
                    continue;
                }
                if (i_ >= s_.size())
                    return fail ("unexpected end of JSON");
                const char e = s_[i_++];
                switch (e)
                {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u':
                    {
                        if (i_ + 4 > s_.size())
                            return fail ("invalid \\u escape");
                        unsigned cp = 0;
                        for (int k = 0; k < 4; ++k)
                        {
                            const char h = s_[i_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (unsigned) (h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (unsigned) (h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (unsigned) (h - 'A' + 10);
                            else return fail ("invalid \\u escape");
                        }
                        // UTF-8 of the code unit (surrogates kept as they are: the names compared are ASCII)
                        if (cp < 0x80) out += (char) cp;
                        else if (cp < 0x800)
                        {
                            out += (char) (0xC0 | (cp >> 6));
                            out += (char) (0x80 | (cp & 0x3F));
                        }
                        else
                        {
                            out += (char) (0xE0 | (cp >> 12));
                            out += (char) (0x80 | ((cp >> 6) & 0x3F));
                            out += (char) (0x80 | (cp & 0x3F));
                        }
                        break;
                    }
                    default: return fail ("invalid escape in a JSON string");
                }
            }
            return fail ("unterminated JSON string");
        }
        bool array (JVal& v, int depth)
        {
            v.t = JVal::T::array;
            ++i_;
            skip();
            if (i_ < s_.size() && s_[i_] == ']')
            {
                ++i_;
                return true;
            }
            while (true)
            {
                v.arr.emplace_back();
                skip();
                if (! value (v.arr.back(), depth + 1))
                    return false;
                skip();
                if (i_ < s_.size() && s_[i_] == ',')
                {
                    ++i_;
                    continue;
                }
                if (i_ < s_.size() && s_[i_] == ']')
                {
                    ++i_;
                    return true;
                }
                return fail ("expected ',' or ']' in a JSON array");
            }
        }
        bool object (JVal& v, int depth)
        {
            v.t = JVal::T::object;
            ++i_;
            skip();
            if (i_ < s_.size() && s_[i_] == '}')
            {
                ++i_;
                return true;
            }
            while (true)
            {
                skip();
                if (i_ >= s_.size() || s_[i_] != '"')
                    return fail ("expected a key in a JSON object");
                std::string key;
                if (! string (key))
                    return false;
                skip();
                if (i_ >= s_.size() || s_[i_] != ':')
                    return fail ("expected ':' in a JSON object");
                ++i_;
                skip();
                v.obj.emplace_back (std::move (key), JVal());
                if (! value (v.obj.back().second, depth + 1))
                    return false;
                skip();
                if (i_ < s_.size() && s_[i_] == ',')
                {
                    ++i_;
                    continue;
                }
                if (i_ < s_.size() && s_[i_] == '}')
                {
                    ++i_;
                    return true;
                }
                return fail ("expected ',' or '}' in a JSON object");
            }
        }
    };

    /** float (x) of a JSON number or bool (Python's float () of an int / float / bool). */
    bool toFloat (const JVal* v, double& x) noexcept
    {
        if (v == nullptr)
            return false;
        if (v->t == JVal::T::number)
        {
            x = v->num;
            return true;
        }
        if (v->t == JVal::T::boolean)
        {
            x = v->b ? 1.0 : 0.0;
            return true;
        }
        return false;
    }

    // ---- writer: json.dumps (obj, indent=1)
    struct JWriter
    {
        std::string out;
        int level = 0;
        void nl() { out += '\n'; out.append ((size_t) level, ' '); }
    };
}

// mirrors edit.TakeEdits.dumps (json.dumps (to_json (), indent=1))
std::string toJson (const TakeEdits& edits)
{
    const TakeEdits c = edits.canonical();
    JWriter w;
    auto key = [&w] (const char* k, bool first)
    {
        if (! first)
            w.out += ',';
        w.nl();
        w.out += '"';
        w.out += k;
        w.out += "\": ";
    };
    w.out += '{';
    ++w.level;
    key ("format", true);
    w.out += "\"nazori-take-edits\"";
    key ("version", false);
    w.out += '1';
    key ("notes", false);
    if (c.notes.empty())
        w.out += "[]";
    else
    {
        w.out += '[';
        ++w.level;
        for (size_t i = 0; i < c.notes.size(); ++i)
        {
            const NoteEdit& e = c.notes[i];
            if (i)
                w.out += ',';
            w.nl();
            w.out += '{';
            ++w.level;
            key ("t0", true);
            w.out += jsonFloat (e.t0);
            key ("t1", false);
            w.out += jsonFloat (e.t1);
            key ("centre_when_edited", false);
            w.out += jsonFloat (e.centreWhenEdited);
            key ("set", false);
            bool anySet = false;
            for (const PropInfo& p : kProps)
                anySet = anySet || (e.set & p.bit);
            if (! anySet)
                w.out += "[]";
            else
            {
                w.out += '[';
                ++w.level;
                bool first = true;
                for (const PropInfo& p : kProps)
                {
                    if (! (e.set & p.bit))
                        continue;
                    if (! first)
                        w.out += ',';
                    first = false;
                    w.nl();
                    w.out += '"';
                    w.out += p.name;
                    w.out += '"';
                }
                --w.level;
                w.nl();
                w.out += ']';
            }
            for (const PropInfo& p : kProps)
            {
                if (p.field == nullptr || ! (e.set & p.bit))
                    continue;
                key (p.field, false);
                w.out += jsonFloat (*e.field (p.bit));
            }
            if (! e.timeHandles.empty())
            {
                key ("time_handles", false);
                w.out += '[';
                ++w.level;
                for (size_t h = 0; h < e.timeHandles.size(); ++h)
                {
                    if (h)
                        w.out += ',';
                    w.nl();
                    w.out += '[';
                    ++w.level;
                    w.nl();
                    w.out += jsonFloat (e.timeHandles[h].first);
                    w.out += ',';
                    w.nl();
                    w.out += jsonFloat (e.timeHandles[h].second);
                    --w.level;
                    w.nl();
                    w.out += ']';
                }
                --w.level;
                w.nl();
                w.out += ']';
            }
            --w.level;
            w.nl();
            w.out += '}';
        }
        --w.level;
        w.nl();
        w.out += ']';
    }
    key ("boundaries", false);
    if (c.boundaries.empty())
        w.out += "[]";
    else
    {
        w.out += '[';
        ++w.level;
        for (size_t i = 0; i < c.boundaries.size(); ++i)
        {
            if (i)
                w.out += ',';
            w.nl();
            w.out += '{';
            ++w.level;
            key ("t", true);
            w.out += jsonFloat (c.boundaries[i].t);
            key ("kind", false);
            w.out += '"';
            w.out += kKindNames[std::min<int> ((int) c.boundaries[i].kind, 3)];
            w.out += '"';
            --w.level;
            w.nl();
            w.out += '}';
        }
        --w.level;
        w.nl();
        w.out += ']';
    }
    key ("protected_areas", false);
    if (c.protectedAreas.empty())
        w.out += "[]";
    else
    {
        w.out += '[';
        ++w.level;
        for (size_t i = 0; i < c.protectedAreas.size(); ++i)
        {
            if (i)
                w.out += ',';
            w.nl();
            w.out += '{';
            ++w.level;
            key ("t0", true);
            w.out += jsonFloat (c.protectedAreas[i].t0);
            key ("t1", false);
            w.out += jsonFloat (c.protectedAreas[i].t1);
            --w.level;
            w.nl();
            w.out += '}';
        }
        --w.level;
        w.nl();
        w.out += ']';
    }
    --w.level;
    w.nl();
    w.out += '}';
    return w.out;
}

// mirrors edit.TakeEdits.from_json (and NoteEdit.from_json)
bool fromJson (const std::string& text, TakeEdits& out, std::string* error) noexcept
{
    auto bad = [&] (const std::string& m)
    {
        if (error)
            *error = m;
        return false;
    };
    try
    {
        JVal root;
        std::string err;
        if (! JParser (text).parse (root, err))
            return bad (err);
        if (root.t != JVal::T::object)
            return bad ("not a nazori-take-edits document");
        if (const JVal* f = root.get ("format"))
            if (f->t != JVal::T::string || f->str != "nazori-take-edits")
                return bad ("not a nazori-take-edits document");
        if (const JVal* v = root.get ("version"))
        {
            double x = 0.0;
            if (! toFloat (v, x) || ! std::isfinite (x) || std::trunc (x) != 1.0)   // int (version) != 1
                return bad ("take edits version not supported");
        }
        TakeEdits te;
        if (const JVal* bs = root.get ("boundaries"))
        {
            if (bs->t != JVal::T::array)
                return bad ("boundaries is not a list");
            for (const JVal& b : bs->arr)
            {
                if (b.t != JVal::T::object)
                    return bad ("a boundary edit is not an object");
                const JVal* k = b.get ("kind");
                if (k == nullptr)
                    return bad ("a boundary edit has no kind");
                int kind = -1;
                for (int i = 0; i < 4; ++i)
                    if (k->t == JVal::T::string && k->str == kKindNames[i])
                        kind = i;
                if (kind < 0)
                    return bad ("unknown boundary kind");
                double t = 0.0;
                if (! toFloat (b.get ("t"), t))
                    return bad ("a boundary edit has no time");
                te.boundaries.push_back ({ t, (BoundaryEdit::Kind) kind });
            }
        }
        if (const JVal* ns = root.get ("notes"))
        {
            if (ns->t != JVal::T::array)
                return bad ("notes is not a list");
            for (const JVal& d : ns->arr)
            {
                if (d.t != JVal::T::object)
                    return bad ("a note edit is not an object");
                NoteEdit e;
                if (! toFloat (d.get ("t0"), e.t0) || ! toFloat (d.get ("t1"), e.t1))
                    return bad ("a note edit has no t0 / t1");
                if (const JVal* cw = d.get ("centre_when_edited"))
                    if (! toFloat (cw, e.centreWhenEdited))
                        return bad ("centre_when_edited is not a number");
                uint32_t bits = 0;
                if (const JVal* s = d.get ("set"))
                {
                    if (s->t != JVal::T::array)
                        return bad ("set is not a list");
                    for (const JVal& nm : s->arr)
                    {
                        uint32_t bit = 0;
                        for (const PropInfo& p : kProps)
                            if (nm.t == JVal::T::string && nm.str == p.name)
                                bit = p.bit;
                        if (bit == 0)
                            return bad ("unknown note property");
                        bits |= bit;
                    }
                }
                e.set = bits;
                for (const PropInfo& p : kProps)
                {
                    if (p.field == nullptr || ! (bits & p.bit))
                        continue;
                    if (! toFloat (d.get (p.field), *e.field (p.bit)))
                        return bad (std::string ("missing value ") + p.field);
                }
                if (const JVal* th = d.get ("time_handles"))
                {
                    if (th->t != JVal::T::array)
                        return bad ("time_handles is not a list");
                    for (const JVal& h : th->arr)
                    {
                        if (h.t != JVal::T::array || h.arr.size() != 2)
                            return bad ("a time handle is not a pair");
                        double a = 0.0, b = 0.0;
                        if (! toFloat (&h.arr[0], a) || ! toFloat (&h.arr[1], b))
                            return bad ("a time handle is not a pair of numbers");
                        e.timeHandles.emplace_back (a, b);
                    }
                }
                te.notes.push_back (std::move (e));
            }
        }
        if (const JVal* as = root.get ("protected_areas"))
        {
            if (as->t != JVal::T::array)
                return bad ("protected_areas is not a list");
            for (const JVal& a : as->arr)
            {
                if (a.t != JVal::T::object)
                    return bad ("a protected area is not an object");
                ProtectedArea p;
                if (! toFloat (a.get ("t0"), p.t0) || ! toFloat (a.get ("t1"), p.t1))
                    return bad ("a protected area has no t0 / t1");
                te.protectedAreas.push_back (p);
            }
        }
        out = std::move (te);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        return bad ("out of memory");
    }
    catch (...)
    {
        return bad ("internal error");
    }
}

//==============================================================================
// the archive blob

namespace
{
    constexpr size_t kHeaderBytes = 4 + 4 + 4 + 8 + 8;

    /** Bounds-checked little-endian reader. */
    struct Reader
    {
        const uint8_t* p;
        size_t n, i = 0;
        bool need (size_t k) const noexcept { return k <= n - i; }
        uint8_t u8() noexcept { return p[i++]; }
        uint16_t u16() noexcept
        {
            const uint16_t v = (uint16_t) (p[i] | (p[i + 1] << 8));
            i += 2;
            return v;
        }
        uint32_t u32() noexcept
        {
            const uint32_t v = read32 (p + i);
            i += 4;
            return v;
        }
        uint64_t u64() noexcept
        {
            const uint64_t v = read64 (p + i);
            i += 8;
            return v;
        }
        double f64() noexcept
        {
            const uint64_t b = u64();
            double x;
            std::memcpy (&x, &b, 8);
            return x;
        }
    };

    /** One pass over the payload's edits: with fill == nullptr only the structure is checked. A property bit outside
        knownBits is newerFormat. */
    BlobStatus walkEdits (Reader& rd, TakeEdits* fill, std::string& why, uint32_t knownBits) noexcept
    {
        auto corrupt = [&] (const char* m) { why = m; return BlobStatus::corrupt; };
        if (! rd.need (4))
            return corrupt ("truncated");
        const uint32_t n = rd.u32();
        if (n > kMaxNoteEdits)
            return corrupt ("too many note edits");
        if (fill)
            fill->notes.resize (n);
        for (uint32_t i = 0; i < n; ++i)
        {
            if (! rd.need (28))
                return corrupt ("truncated");
            const double t0 = rd.f64(), t1 = rd.f64(), cw = rd.f64();
            const uint32_t set = rd.u32();
            if (! (std::isfinite (t0) && std::isfinite (t1) && std::isfinite (cw)))
                return corrupt ("a value is not finite");
            if (set & ~knownBits)
            {
                why = "unknown property bit";
                return BlobStatus::newerFormat;
            }
            NoteEdit* e = fill ? &fill->notes[i] : nullptr;
            if (e)
            {
                e->t0 = t0;
                e->t1 = t1;
                e->centreWhenEdited = cw;
                e->set = set;
            }
            for (const PropInfo& p : kProps)
            {
                if (! (set & p.bit))
                    continue;
                if (! rd.need (8))
                    return corrupt ("truncated");
                const double v = rd.f64();
                if (! std::isfinite (v))
                    return corrupt ("a value is not finite");
                if (e && p.field != nullptr)
                    *e->field (p.bit) = v;
            }
            if (! rd.need (2))
                return corrupt ("truncated");
            const uint16_t h = rd.u16();
            if (! rd.need ((size_t) h * 16))
                return corrupt ("truncated");
            if (e)
                e->timeHandles.resize (h);
            for (uint16_t k = 0; k < h; ++k)
            {
                const double a = rd.f64(), b = rd.f64();
                if (! (std::isfinite (a) && std::isfinite (b)))
                    return corrupt ("a value is not finite");
                if (e)
                    e->timeHandles[k] = { a, b };
            }
        }
        if (! rd.need (4))
            return corrupt ("truncated");
        const uint32_t m = rd.u32();
        if (m > kMaxBoundaryEdits)
            return corrupt ("too many boundary edits");
        if (! rd.need ((size_t) m * 9))
            return corrupt ("truncated");
        if (fill)
            fill->boundaries.resize (m);
        for (uint32_t i = 0; i < m; ++i)
        {
            const uint8_t kind = rd.u8();
            const double t = rd.f64();
            if (kind > 3)
            {
                why = "unknown boundary kind";
                return BlobStatus::newerFormat;
            }
            if (! std::isfinite (t))
                return corrupt ("a value is not finite");
            if (fill)
                fill->boundaries[i] = { t, (BoundaryEdit::Kind) kind };
        }
        if (! rd.need (4))
            return corrupt ("truncated");
        const uint32_t pa = rd.u32();
        if (pa > kMaxProtectedAreas)
            return corrupt ("too many protected areas");
        if (! rd.need ((size_t) pa * 16))
            return corrupt ("truncated");
        if (fill)
            fill->protectedAreas.resize (pa);
        for (uint32_t i = 0; i < pa; ++i)
        {
            const double a = rd.f64(), b = rd.f64();
            if (! (std::isfinite (a) && std::isfinite (b)))
                return corrupt ("a value is not finite");
            if (fill)
                fill->protectedAreas[i] = { a, b };
        }
        if (rd.i != rd.n)
            return corrupt ("trailing bytes");
        return BlobStatus::ok;
    }
}

const char* toString (BlobStatus s) noexcept
{
    switch (s)
    {
        case BlobStatus::ok: return "ok";
        case BlobStatus::corrupt: return "corrupt";
        case BlobStatus::newerFormat: return "newer format";
        case BlobStatus::outOfMemory: return "out of memory";
    }
    return "corrupt";
}

uint32_t blobFormat (const TakeEdits& edits) noexcept
{
    for (const NoteEdit& e : edits.notes)
        if (e.set & NoteProp::kP2Composed)
            return 2;
    return 1;
}

std::vector<uint8_t> encodeBlob (const StoredEdits& s)
{
    if (checkEdits (s.edits) != nullptr || ! std::isfinite (s.sourceRate))
        return {};
    const TakeEdits c = s.edits.canonical();
    const size_t payload = 16 + encodedSize (c);
    if (payload > kMaxBlobBytes)
        return {};
    std::vector<uint8_t> out;
    out.reserve (kHeaderBytes + payload);
    Writer w { out };
    out.push_back ('N');
    out.push_back ('Z');
    out.push_back ('E');
    out.push_back ('D');
    w.u32 (blobFormat (c));
    w.u32 (s.algorithm);
    w.u64 ((uint64_t) payload);
    w.u64 (0);                                           // the checksum, written below
    w.f64 (s.sourceRate);
    w.u64 (s.revision);
    encodeCanonical (c, out);
    const uint64_t sum = blobChecksum (out.data(), out.size());
    for (int i = 0; i < 8; ++i)
        out[20 + (size_t) i] = (uint8_t) (sum >> (8 * i));
    return out;
}

uint64_t blobChecksum (const uint8_t* blob, size_t size) noexcept
{
    if (blob == nullptr || size < kHeaderBytes)
        return 0;
    const uint64_t headerSeed = xxh64 (blob, 20, kEditsHashSeed);      // magic, format, algorithm, payload size
    return xxh64 (blob + kHeaderBytes, size - kHeaderBytes, headerSeed);
}

BlobStatus decodeBlob (const uint8_t* data, size_t size, StoredEdits& out, std::string* why, uint32_t maxFormat,
                       uint32_t knownBits) noexcept
{
    std::string w;
    auto done = [&] (BlobStatus st)
    {
        if (why)
            *why = w;
        return st;
    };
    if (data == nullptr || size < kHeaderBytes || std::memcmp (data, "NZED", 4) != 0)
    {
        w = "not an edits blob";
        return done (BlobStatus::corrupt);
    }
    if (size > kHeaderBytes + kMaxBlobBytes)
    {
        w = "larger than 16 MiB";
        return done (BlobStatus::corrupt);
    }
    const uint32_t format = read32 (data + 4);
    const uint32_t algorithm = read32 (data + 8);
    const uint64_t payload = read64 (data + 12);
    const uint64_t sum = read64 (data + 20);
    if (format == 0)
    {
        w = "format 0";
        return done (BlobStatus::corrupt);
    }
    if (format > maxFormat)                              // a newer writer: kept verbatim, its checksum not ours
    {
        w = "newer format";
        return done (BlobStatus::newerFormat);
    }
    if (payload != (uint64_t) (size - kHeaderBytes))
    {
        w = "payload size does not match";
        return done (BlobStatus::corrupt);
    }
    if (blobChecksum (data, size) != sum)
    {
        w = "checksum";
        return done (BlobStatus::corrupt);
    }
    Reader rd { data + kHeaderBytes, size - kHeaderBytes };
    if (! rd.need (16))
    {
        w = "truncated";
        return done (BlobStatus::corrupt);
    }
    const double rate = rd.f64();
    const uint64_t revision = rd.u64();
    if (! std::isfinite (rate))
    {
        w = "a value is not finite";
        return done (BlobStatus::corrupt);
    }
    // pass 1: structure and counts, nothing allocated
    const size_t editsAt = rd.i;
    const BlobStatus st = walkEdits (rd, nullptr, w, knownBits);
    if (st != BlobStatus::ok)
        return done (st);
    // pass 2: fill
    try
    {
        StoredEdits s;
        s.sourceRate = rate;
        s.revision = revision;
        s.algorithm = algorithm;
        rd.i = editsAt;
        const BlobStatus st2 = walkEdits (rd, &s.edits, w, knownBits);
        if (st2 != BlobStatus::ok)
            return done (st2);
        out = std::move (s);
        return done (BlobStatus::ok);
    }
    catch (...)
    {
        w = "out of memory";
        return done (BlobStatus::outOfMemory);
    }
}

} // namespace nazori::edit
