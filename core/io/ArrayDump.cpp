// Named-array container and its file format (see ArrayDump.h).
#include "ArrayDump.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>

namespace nazori::io
{

namespace
{
    constexpr uint8_t kMagic[8] = { 'N', 'Z', 'D', 'U', 'M', 'P', 0, 1 };
    constexpr int kMaxDims = 8;

    bool hostIsLittleEndian() noexcept
    {
        const uint16_t probe = 1;
        uint8_t b;
        std::memcpy (&b, &probe, 1);
        return b == 1;
    }

    template <typename T>
    void putLE (std::vector<uint8_t>& out, T v)
    {
        for (size_t i = 0; i < sizeof (T); ++i)
            out.push_back ((uint8_t) (((uint64_t) v >> (8 * i)) & 0xff));
    }

    struct Reader
    {
        const uint8_t* p;
        size_t size, pos = 0;

        bool take (size_t n) const noexcept { return n <= size - pos; }
        template <typename T>
        bool get (T& v) noexcept
        {
            if (! take (sizeof (T)))
                return false;
            uint64_t acc = 0;
            for (size_t i = 0; i < sizeof (T); ++i)
                acc |= (uint64_t) p[pos + i] << (8 * i);
            pos += sizeof (T);
            v = (T) acc;
            return true;
        }
    };
}

size_t itemSize (DType t) noexcept
{
    switch (t)
    {
        case DType::f64: case DType::i64: return 8;
        case DType::f32: case DType::i32: return 4;
        case DType::u8: case DType::i8: case DType::boolean: case DType::str: return 1;
    }
    return 0;
}

const char* toString (DType t) noexcept
{
    switch (t)
    {
        case DType::f64: return "float64";
        case DType::i64: return "int64";
        case DType::u8: return "uint8";
        case DType::f32: return "float32";
        case DType::i32: return "int32";
        case DType::i8: return "int8";
        case DType::boolean: return "bool";
        case DType::str: return "str";
    }
    return "?";
}

int64_t Array::numElements() const noexcept
{
    int64_t n = 1;
    for (auto s : shape)
        n *= s;
    return n;
}

//==============================================================================
void ArrayDump::put (const std::string& name, DType dtype, const void* data, std::vector<int64_t> shape)
{
    Array a;
    a.name = name;
    a.dtype = dtype;
    a.shape = std::move (shape);
    const size_t n = (size_t) std::max<int64_t> (a.numElements(), 0);
    a.bytes.resize (n * itemSize (dtype));
    if (! a.bytes.empty())
        std::memcpy (a.bytes.data(), data, a.bytes.size());     // host is little-endian (checked in save / load)
    for (auto& e : arrays_)
        if (e.name == name)
        {
            e = std::move (a);
            return;
        }
    arrays_.push_back (std::move (a));
}

void ArrayDump::addF64 (const std::string& n, const double* d, std::vector<int64_t> s) { put (n, DType::f64, d, std::move (s)); }
void ArrayDump::addI64 (const std::string& n, const int64_t* d, std::vector<int64_t> s) { put (n, DType::i64, d, std::move (s)); }
void ArrayDump::addU8 (const std::string& n, const uint8_t* d, std::vector<int64_t> s) { put (n, DType::u8, d, std::move (s)); }
void ArrayDump::addF32 (const std::string& n, const float* d, std::vector<int64_t> s) { put (n, DType::f32, d, std::move (s)); }
void ArrayDump::addI32 (const std::string& n, const int32_t* d, std::vector<int64_t> s) { put (n, DType::i32, d, std::move (s)); }
void ArrayDump::addI8 (const std::string& n, const int8_t* d, std::vector<int64_t> s) { put (n, DType::i8, d, std::move (s)); }

void ArrayDump::addBool (const std::string& name, const uint8_t* data, std::vector<int64_t> shape)
{
    put (name, DType::boolean, data, std::move (shape));
    for (auto& e : arrays_)
        if (e.name == name)
            for (auto& b : e.bytes)
                b = b != 0 ? 1 : 0;
}

void ArrayDump::addString (const std::string& name, const std::string& s)
{
    put (name, DType::str, s.data(), { (int64_t) s.size() });
}

bool ArrayDump::save (const std::string& path, std::string& error) const noexcept
{
    try
    {
        if (! hostIsLittleEndian())
        {
            error = "big-endian host not supported";
            return false;
        }
        std::vector<uint8_t> head;
        head.insert (head.end(), kMagic, kMagic + 8);
        putLE<uint32_t> (head, (uint32_t) arrays_.size());
        FILE* f = std::fopen (path.c_str(), "wb");
        if (f == nullptr)
        {
            error = "cannot write " + path;
            return false;
        }
        bool ok = std::fwrite (head.data(), 1, head.size(), f) == head.size();
        for (const auto& a : arrays_)
        {
            if (! ok)
                break;
            if (a.name.size() > 0xffff || a.shape.size() > (size_t) kMaxDims)
            {
                error = "array '" + a.name + "': name too long or too many dimensions";
                ok = false;
                break;
            }
            std::vector<uint8_t> rec;
            putLE<uint16_t> (rec, (uint16_t) a.name.size());
            rec.insert (rec.end(), a.name.begin(), a.name.end());
            rec.push_back ((uint8_t) a.dtype);
            rec.push_back ((uint8_t) a.shape.size());
            for (auto s : a.shape)
                putLE<int64_t> (rec, s);
            putLE<uint64_t> (rec, (uint64_t) a.bytes.size());
            ok = std::fwrite (rec.data(), 1, rec.size(), f) == rec.size()
                 && (a.bytes.empty() || std::fwrite (a.bytes.data(), 1, a.bytes.size(), f) == a.bytes.size());
        }
        ok = (std::fclose (f) == 0) && ok;
        if (! ok && error.empty())
            error = "write failed: " + path;
        return ok;
    }
    catch (const std::bad_alloc&)
    {
        error = "out of memory";
    }
    catch (...)
    {
        error = "unexpected error";
    }
    return false;
}

bool ArrayDump::load (const std::string& path, ArrayDump& out, std::string& error) noexcept
{
    out.arrays_.clear();
    try
    {
        FILE* f = std::fopen (path.c_str(), "rb");
        if (f == nullptr)
        {
            error = "cannot open " + path;
            return false;
        }
        std::vector<uint8_t> d;
        uint8_t buf[1 << 16];
        size_t n;
        while ((n = std::fread (buf, 1, sizeof buf, f)) > 0)
            d.insert (d.end(), buf, buf + n);
        std::fclose (f);
        return parse (d.data(), d.size(), out, error);
    }
    catch (const std::bad_alloc&)
    {
        error = "out of memory";
    }
    catch (...)
    {
        error = "unexpected error";
    }
    out.arrays_.clear();
    return false;
}

bool ArrayDump::parse (const uint8_t* data, size_t size, ArrayDump& out, std::string& error) noexcept
{
    out.arrays_.clear();
    try
    {
        if (! hostIsLittleEndian())
        {
            error = "big-endian host not supported";
            return false;
        }
        Reader r { data, size };
        if (! r.take (8) || std::memcmp (data, kMagic, 6) != 0)
        {
            error = "not an array dump";
            return false;
        }
        if (data[6] != 0 || data[7] != kMagic[7])
        {
            error = "unsupported array dump version";
            return false;
        }
        r.pos = 8;
        uint32_t count = 0;
        if (! r.get (count))
        {
            error = "truncated header";
            return false;
        }
        std::vector<Array> arrays;
        for (uint32_t i = 0; i < count; ++i)
        {
            Array a;
            uint16_t nameLen = 0;
            uint8_t dtype = 0, ndim = 0;
            if (! r.get (nameLen) || ! r.take (nameLen))
            {
                error = "truncated record";
                return false;
            }
            a.name.assign ((const char*) data + r.pos, nameLen);
            r.pos += nameLen;
            if (! r.get (dtype) || ! r.get (ndim))
            {
                error = "truncated record";
                return false;
            }
            a.dtype = (DType) dtype;
            if (itemSize (a.dtype) == 0 || ndim > kMaxDims)
            {
                error = "array '" + a.name + "': bad dtype or ndim";
                return false;
            }
            uint64_t elements = 1;
            for (int k = 0; k < ndim; ++k)
            {
                int64_t s = 0;
                if (! r.get (s) || s < 0 || (s > 0 && elements > (uint64_t) std::numeric_limits<int64_t>::max() / (uint64_t) s))
                {
                    error = "array '" + a.name + "': bad shape";
                    return false;
                }
                elements *= (uint64_t) s;
                a.shape.push_back (s);
            }
            uint64_t nbytes = 0;
            if (! r.get (nbytes) || elements > std::numeric_limits<uint64_t>::max() / 8
                || nbytes != elements * itemSize (a.dtype) || ! r.take ((size_t) nbytes))
            {
                error = "array '" + a.name + "': size does not match its shape or the file";
                return false;
            }
            a.bytes.assign (data + r.pos, data + r.pos + nbytes);
            r.pos += (size_t) nbytes;
            for (const auto& e : arrays)
                if (e.name == a.name)
                {
                    error = "duplicate array name '" + a.name + "'";
                    return false;
                }
            arrays.push_back (std::move (a));
        }
        if (r.pos != size)
        {
            error = "trailing bytes after the last array";
            return false;
        }
        out.arrays_ = std::move (arrays);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "out of memory";
    }
    catch (...)
    {
        error = "unexpected error";
    }
    out.arrays_.clear();
    return false;
}

//==============================================================================
const Array* ArrayDump::find (const std::string& name) const noexcept
{
    for (const auto& a : arrays_)
        if (a.name == name)
            return &a;
    return nullptr;
}

namespace
{
    template <typename T>
    T readItem (const Array& a, size_t i) noexcept
    {
        T v;
        std::memcpy (&v, a.bytes.data() + i * sizeof (T), sizeof (T));
        return v;
    }

    bool toDouble (const Array& a, size_t i, double& v) noexcept
    {
        switch (a.dtype)
        {
            case DType::f64: v = readItem<double> (a, i); return true;
            case DType::f32: v = (double) readItem<float> (a, i); return true;
            case DType::i64: v = (double) readItem<int64_t> (a, i); return true;
            case DType::i32: v = (double) readItem<int32_t> (a, i); return true;
            case DType::i8: v = (double) readItem<int8_t> (a, i); return true;
            case DType::u8: case DType::boolean: v = (double) a.bytes[i]; return true;
            case DType::str: return false;
        }
        return false;
    }

    bool toInt (const Array& a, size_t i, int64_t& v) noexcept
    {
        switch (a.dtype)
        {
            case DType::i64: v = readItem<int64_t> (a, i); return true;
            case DType::i32: v = readItem<int32_t> (a, i); return true;
            case DType::i8: v = readItem<int8_t> (a, i); return true;
            case DType::u8: case DType::boolean: v = a.bytes[i]; return true;
            default: return false;
        }
    }
}

bool ArrayDump::getF64 (const std::string& name, std::vector<double>& out, std::vector<int64_t>* shape) const
{
    const Array* a = find (name);
    if (a == nullptr || a->dtype == DType::str)
        return false;
    const size_t n = (size_t) a->numElements();
    out.resize (n);
    for (size_t i = 0; i < n; ++i)
        toDouble (*a, i, out[i]);
    if (shape != nullptr)
        *shape = a->shape;
    return true;
}

bool ArrayDump::getI64 (const std::string& name, std::vector<int64_t>& out, std::vector<int64_t>* shape) const
{
    const Array* a = find (name);
    if (a == nullptr)
        return false;
    const size_t n = (size_t) a->numElements();
    out.resize (n);
    for (size_t i = 0; i < n; ++i)
        if (! toInt (*a, i, out[i]))
            return false;
    if (shape != nullptr)
        *shape = a->shape;
    return true;
}

double ArrayDump::scalarF64 (const std::string& name, double fallback) const
{
    const Array* a = find (name);
    double v;
    if (a == nullptr || a->numElements() < 1 || ! toDouble (*a, 0, v))
        return fallback;
    return v;
}

int64_t ArrayDump::scalarI64 (const std::string& name, int64_t fallback) const
{
    const Array* a = find (name);
    int64_t v;
    if (a == nullptr || a->numElements() < 1)
        return fallback;
    if (toInt (*a, 0, v))
        return v;
    double d;
    if (toDouble (*a, 0, d) && std::isfinite (d) && d == std::floor (d) && std::fabs (d) < 9.2e18)
        return (int64_t) d;
    return fallback;
}

std::string ArrayDump::getString (const std::string& name) const
{
    const Array* a = find (name);
    if (a == nullptr || a->dtype != DType::str)
        return {};
    return std::string ((const char*) a->bytes.data(), a->bytes.size());
}

} // namespace nazori::io
