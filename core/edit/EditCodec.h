// Encodings of the note editor's edits (DESIGN_edit 5.2, 5.4): XXH64, the canonical payload and hash of TakeEdits
// (edit.TakeEdits.encode / hash), its JSON form (edit.TakeEdits.to_json / from_json, "nazori-take-edits" version 1)
// and the archive blob "NZED" of DESIGN_edit 5.4 (not in the Python: the oracle stops at the payload layout).
//
// Every encoding is little-endian whatever the host. Parsers are bounds-checked, never throw (std::bad_alloc is
// caught and reported as a failure) and allocate nothing per item before the counts have been checked.
#pragma once

#include "EditTypes.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nazori::edit
{

/** XXH64 (the reference algorithm, little-endian reads; edit.xxh64). Checked against xxHash's published sanity
    vectors (tools/parity/check_edit.py, part codec). */
uint64_t xxh64 (const uint8_t* data, size_t size, uint64_t seed) noexcept;

/** The seed of TakeEdits::hash and of the blob's checksum: the bytes "NZEDITS1" read as a little-endian u64. */
constexpr uint64_t kEditsHashSeed = 0x3153544944455A4EULL;

/** Limits of what is accepted (DESIGN_edit 5.4): note edits per take, time handles per note edit, blob size. */
constexpr size_t kMaxNoteEdits = 65536;
constexpr size_t kMaxTimeHandles = 65535;
constexpr size_t kMaxBoundaryEdits = 65536;
constexpr size_t kMaxProtectedAreas = 65536;
constexpr size_t kMaxBlobBytes = size_t (16) << 20;

/** edit.check_edits: why these edits cannot be stored or composed, or nullptr: a value that is not finite, more than
    the limits above, a property bit outside knownBits (NoteProp::kAll; NoteProp::kP1All is the P1 rule). (TakeEdits
    from the editor always pass; the composition itself also runs on edits that do not, with the Python's arithmetic.) */
const char* checkEdits (const TakeEdits& edits, uint32_t knownBits = NoteProp::kAll) noexcept;

//==============================================================================
// JSON ("nazori-take-edits", version 1)

/** TakeEdits.dumps (): json.dumps (to_json (), indent=1) of the canonical edits, character for character (floats as
    Python's repr, NaN / Infinity as Python's json writes them). May throw std::bad_alloc. */
std::string toJson (const TakeEdits& edits);

/** TakeEdits.from_json: parses the JSON text (any whitespace). The order of the items is kept (not canonical, as the
    Python). False (and *error) where the Python raises: not JSON, another format, a version other than 1, an unknown
    property name or boundary kind, a missing t0 / t1 / t / kind or value of a set property, a value of the wrong
    type. Never throws. */
bool fromJson (const std::string& text, TakeEdits& out, std::string* error = nullptr) noexcept;

//==============================================================================
// The archive blob (DESIGN_edit 5.4)

/** What the archive stores per audio modification: the edits in SOURCE time plus the blob header's fields. */
struct StoredEdits
{
    TakeEdits edits;                            // source seconds
    double sourceRate = 0.0;                    // informational
    uint64_t revision = 0;                      // bumped on every change
    uint32_t algorithm = kSegmentationAlgorithm;   // the segmentation the edits were made against
};

/** The newest blob format written and read here (edit.EDITS_BLOB_FORMAT). P1 builds read format 1 only. */
constexpr uint32_t kEditsBlobFormat = 2;

/** edit.blob_format: 2 when some note edit sets a property of NoteProp::kP2Composed (transitionIn, attack, formant,
    macroPitch: a P1 build stores them without composing them, or does not know them), else 1. A P1 reader keeps a
    format-2 blob verbatim as newerFormat (read only) instead of composing without them; edits without those
    properties keep their P1 blob byte for byte. */
uint32_t blobFormat (const TakeEdits& edits) noexcept;

/** edit.encode_blob: "NZED" | u32 format (blobFormat) | u32 segmentation algorithm | u64 payload bytes | u64 checksum
    | payload: f64 source rate | u64 revision | TakeEdits::encode () of the edits (canonical). The checksum covers every
    other byte of the blob: blobChecksum. Empty when the edits do not pass checkEdits, the rate is not finite or the
    payload would exceed kMaxBlobBytes. May throw std::bad_alloc. */
std::vector<uint8_t> encodeBlob (const StoredEdits& stored);

/** The checksum of a blob of format 1 or 2: XXH64 of the payload (bytes 28 ..) with the seed XXH64 (bytes 0 .. 19,
    seed "NZEDITS1"): the magic, format, algorithm and payload size are covered as well. size must be >= 28. */
uint64_t blobChecksum (const uint8_t* blob, size_t size) noexcept;

enum class BlobStatus : uint8_t
{
    ok = 0,
    corrupt = 1,        // checksum, size or structure wrong: ignore the edits, notice once (DESIGN_edit 5.4)
    newerFormat = 2,    // a format above kEditsBlobFormat, an unknown property bit or boundary kind: keep the blob
                        // verbatim and write it back unchanged; the modification is read-only in the editor
    outOfMemory = 3
};
const char* toString (BlobStatus) noexcept;

/** edit.decode_blob: parses a blob: magic, format (0: corrupt; above maxFormat: newerFormat, before any other check:
    its checksum may be defined differently), payload size, checksum, then two passes over the payload (the first
    checks the structure and the counts against the limits without allocating, the second fills 'out'). A property bit
    outside knownBits or a boundary kind above 3 is newerFormat; trailing bytes, non-finite values and every count
    beyond its limit are corrupt. 'out' is filled only for ok. maxFormat 1 with knownBits NoteProp::kP1All is the P1
    reader (the parity tool checks what an older build makes of a P2 blob). Never throws. */
BlobStatus decodeBlob (const uint8_t* data, size_t size, StoredEdits& out, std::string* why = nullptr,
                       uint32_t maxFormat = kEditsBlobFormat, uint32_t knownBits = NoteProp::kAll) noexcept;

} // namespace nazori::edit
