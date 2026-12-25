// A tiny container of named arrays, written by the C++ tools and read by numpy (tools/parity/arraydump.py), and the
// other way round (Python writes the inputs of a parity run, the C++ tool reads them).
//
// File format (".nzd", all integers little-endian):
//   magic   8 bytes  "NZDUMP" 0x00 0x01   (the last byte is the format version, 1)
//   count   uint32   number of arrays
//   count records, each:
//     nameLen uint16, name (UTF-8, nameLen bytes, unique in the file)
//     dtype   uint8    1 float64, 2 int64, 3 uint8, 4 float32, 5 int32, 6 int8, 7 bool (one byte 0 / 1), 8 UTF-8 string
//     ndim    uint8    0 .. 8 (0 = scalar; a string has ndim 1, shape = its length in bytes)
//     shape   ndim x int64
//     nbytes  uint64   = product (shape) x item size
//     data    nbytes, C order (row-major), little-endian
// Readers check every length against the file size; anything inconsistent fails the whole load.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nazori::io
{

enum class DType : uint8_t { f64 = 1, i64 = 2, u8 = 3, f32 = 4, i32 = 5, i8 = 6, boolean = 7, str = 8 };

/** Item size in bytes (0 for an unknown code). */
size_t itemSize (DType) noexcept;
const char* toString (DType) noexcept;

struct Array
{
    std::string name;
    DType dtype = DType::f64;
    std::vector<int64_t> shape;      // empty = scalar
    std::vector<uint8_t> bytes;      // little-endian, C order

    int64_t numElements() const noexcept;   // product of shape (1 for a scalar)
    int ndim() const noexcept { return (int) shape.size(); }
};

class ArrayDump
{
public:
    //==============================================================================
    // Writing. Adding a name that exists replaces it. shape = {} is a scalar; the data must hold product (shape)
    // elements. These allocate (std::bad_alloc).
    void addF64 (const std::string& name, const double* data, std::vector<int64_t> shape);
    void addI64 (const std::string& name, const int64_t* data, std::vector<int64_t> shape);
    void addU8 (const std::string& name, const uint8_t* data, std::vector<int64_t> shape);
    void addF32 (const std::string& name, const float* data, std::vector<int64_t> shape);
    void addI32 (const std::string& name, const int32_t* data, std::vector<int64_t> shape);
    void addI8 (const std::string& name, const int8_t* data, std::vector<int64_t> shape);
    void addBool (const std::string& name, const uint8_t* data, std::vector<int64_t> shape);   // non-zero = true

    // 1-D conveniences
    void add (const std::string& name, const std::vector<double>& v) { addF64 (name, v.data(), { (int64_t) v.size() }); }
    void add (const std::string& name, const std::vector<int64_t>& v) { addI64 (name, v.data(), { (int64_t) v.size() }); }
    void add (const std::string& name, const std::vector<float>& v) { addF32 (name, v.data(), { (int64_t) v.size() }); }
    void add (const std::string& name, const std::vector<int8_t>& v) { addI8 (name, v.data(), { (int64_t) v.size() }); }
    void add (const std::string& name, const std::vector<uint8_t>& v) { addU8 (name, v.data(), { (int64_t) v.size() }); }
    void addBool (const std::string& name, const std::vector<uint8_t>& v) { addBool (name, v.data(), { (int64_t) v.size() }); }
    void addScalar (const std::string& name, double v) { addF64 (name, &v, {}); }
    void addScalarInt (const std::string& name, int64_t v) { addI64 (name, &v, {}); }
    void addString (const std::string& name, const std::string& s);

    /** Writes the file (creates or replaces it). False with a message on any error. */
    bool save (const std::string& path, std::string& error) const noexcept;

    //==============================================================================
    // Reading
    /** Loads a file written by save() or by arraydump.py. On failure 'out' is empty and error says why. */
    static bool load (const std::string& path, ArrayDump& out, std::string& error) noexcept;
    /** Parses an in-memory image of a file. */
    static bool parse (const uint8_t* data, size_t size, ArrayDump& out, std::string& error) noexcept;

    const std::vector<Array>& arrays() const noexcept { return arrays_; }
    const Array* find (const std::string& name) const noexcept;
    bool has (const std::string& name) const noexcept { return find (name) != nullptr; }

    /** The array as float64 (any numeric dtype converted; int64 beyond 2^53 is rounded); shape optional.
        False if missing or a string. Allocates. */
    bool getF64 (const std::string& name, std::vector<double>& out, std::vector<int64_t>* shape = nullptr) const;
    /** The array as int64 (integer and bool dtypes only). False if missing or not integral. Allocates. */
    bool getI64 (const std::string& name, std::vector<int64_t>& out, std::vector<int64_t>* shape = nullptr) const;
    /** First element as double / int64, or the fallback when missing / empty / not convertible. */
    double scalarF64 (const std::string& name, double fallback) const;
    int64_t scalarI64 (const std::string& name, int64_t fallback) const;
    /** A string array's text ("" when missing). */
    std::string getString (const std::string& name) const;

private:
    void put (const std::string& name, DType dtype, const void* data, std::vector<int64_t> shape);
    std::vector<Array> arrays_;
};

} // namespace nazori::io
