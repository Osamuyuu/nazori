// What Nazori stores per ARA audio modification, and its binary archive format.
//
// Used by the plug-in (doStoreObjectsToStream / doRestoreObjectsFromStream) and by tools/NazoriAraHost (which writes
// archives to set roles and parameters in tests, and decodes what the plug-in stored).
//
// Format (all integers little-endian, independent of the machine):
//   "NZRA"            4 bytes magic
//   u32 version       kArchiveVersion; a newer version is not read (defaults instead)
//   u32 bodySize
//   u32 checksum      FNV-1a (32 bit) of the body
//   body:
//     u32 entryCount
//     entryCount x { u32 recordSize, record }
//   record (fields in this order; a record may be longer than this version knows: the rest is skipped):
//     str  modificationId       persistent ID of the ARA audio modification (u32 length + UTF-8, <= 64 KiB)
//     u8   role                 Role
//     u16  paramCount, paramCount x { u16 ParamId, f64 value }   unknown IDs are skipped, missing ones default
//     str  referenceSourceId    persistent ID of the reference audio source this target followed ("" = none)
//     u32  blobSize + bytes     the analyses of the modification's events (<= 64 MiB): an analysis bundle (below), or
//                               empty (reference events, nothing analysed yet; archives of builds before the bundle)
//     u64  roleEpoch            (optional, added in 0.1.0 before release) when the role was chosen: the latest
//                               user choice wins when tracks disagree (0 = never chosen / unknown)
//     u64  documentId           (optional, same) the document that stored it: a partial restore from another
//                               document (paste) does not carry its choice's age over
//     u32  editsSize + bytes    (optional, the note editor, DESIGN_edit.md 5.4) the modification's manual edits in
//                               source time: core/edit/EditCodec.h's "NZED" blob (<= 16 MiB), or a blob of a newer
//                               Nazori / one that could not be read, kept verbatim; empty = no edits. Archives of
//                               builds before the editor end before this field (= no edits); those builds skip it
//                               (and drop the edits if they store the song again: DESIGN_edit.md risk T8)
//     u32  refsSize + bytes     (optional, same) the frozen references of the modification's takes (DESIGN_edit.md
//                               9.1 step 7): a take references bundle (below), empty = none
//     u32  scaleSize + bytes    (optional, the note editor P2, DESIGN_edit.md 2.3 F5) the key / scale of the note grid of
//                               the modification's track (NoteGridScale, below), empty = none set
//     u32  mixSize + bytes      (optional, 1.1) the track's own share of the correction (TrackMix, below), empty = all of it
//     u32  harmonySize + bytes  (optional, 1.3) what the track is taken for, a double or a harmony (TrackMix::harmony), and the
//                               song's keys (SongKeys, below). Records of builds before it end before this field: their tracks
//                               are doubles (harmony::Mode::off), as they were when the song was made
//
// Parsing is strictly bounds-checked. Corrupt, truncated or future-version data yields no entries (= defaults) and a
// reason, never a crash and never a partially applied archive.
//
// Analysis bundle (the record's blob; DESIGN.md 8: "compact analysis ... so reopening a song needs no re-analysis"):
//   "NZAB" | u32 version 3 | u32 count | count x { u8 kind | u64 takeHash | u32 size | size bytes }
// version: kAnalysisBundleVersion. A bundle of any other version holds analyses this engine does not make (other F0
// tracks, marks and features); it is refused as a whole (readAnalysisBundle false): the record's roles and settings
// stay, the plug-in analyses the takes again and stores a new bundle.
// kind 1 = the take of one of the modification's events (its source range, analysed with the source audio beside it),
// 2 = the reference window that take was aligned to (the reference audio under the event and around it, rendered onto
// it); takeHash = the analysis' content hash (Analysis::contentHash (), = nazori::contentHash (take, context)), by
// which a job finds it again after a reload and which validates it against the audio then (another hash: not used,
// analysed again); bytes = Analysis::serialise () (its own checksum). A bundle that does not parse is ignored as a
// whole (the roles and settings of the record stay).
//
// Take references bundle (the record's refsBlob; DESIGN_edit.md 9.1 step 7: every render of a take with edits uses
// the burst list, burst level and widest frame half of the take's last full render made for its current non-edit
// inputs, so a reloaded song renders exactly what was heard before saving):
//   "NZTR" | u32 version 1 | u32 count | count x { u64 key | u32 size | size bytes }
// key = the shell's key of the take's non-edit inputs (the analyses' content hashes, the context, the parameters:
// Source/DocumentController.cpp takeRefsKey), bytes = RenderRefs::serialise () ("NZRR", its own checksum). A bundle
// that does not parse is ignored as a whole: the takes' next full renders make new references.
#pragma once

#include "Engine.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nazori
{

/** The role of a track (ARA region sequence), stored on every audio modification of that track. */
enum class Role : uint8_t
{
    automatic = 0,      // nothing chosen yet: the top-most track (lowest order index) is the reference
    reference = 1,      // 기준
    target = 2          // 보정 대상
};

const char* toString (Role) noexcept;

/** (P2 F5) The key / scale of the note grid, as a record stores it for its modification's track: the shell keeps a
    track's scale on every modification of the track, the one set last (largest epoch) wins, as a role does. The
    fields of the editor's ui::EditScale (Source/ViewState.h). Blob: "NZSC" | u32 version 1 | u8 type | u8 key |
    u16 customDegrees | f64 tuningCents | u64 epoch (28 bytes). It changes no audio. */
struct NoteGridScale
{
    uint8_t type = 0;                   // ui::EditScale::Type: 0 none, 1 major ... 11 custom
    uint8_t key = 0;                    // the tonic's pitch class 0-11
    uint16_t customDegrees = 1;         // custom: bit d = d semitones above the tonic
    double tuningCents = 0.0;           // the grid shifted by this
    uint64_t epoch = 0;                 // when it was set (larger = later); 0 = never

    /** The same scale (the epoch not compared); every 'none' is the same. */
    bool sameScale (const NoteGridScale& o) const noexcept
    {
        return type == o.type && (type == 0 || (key == o.key && tuningCents == o.tuningCents
                                                && (type != 11 || customDegrees == o.customDegrees)));
    }
    bool operator== (const NoteGridScale& o) const noexcept { return sameScale (o) && epoch == o.epoch; }
    bool operator!= (const NoteGridScale& o) const noexcept { return ! operator== (o); }
};

/** The scale blob (empty when never set: epoch 0 and type 0). */
std::vector<uint8_t> writeNoteGridScale (const NoteGridScale&);
/** Strictly bounds-checked; an empty input is "never set" (true). False (out default) on any problem. */
bool readNoteGridScale (const uint8_t* data, size_t size, NoteGridScale& out) noexcept;

/** How much of each automatic correction a track takes: shares (0 .. 1) of the document's strengths, and what it is taken for. A
    track's mix lives on every modification of the track, as its role does. Blob: "NZMX" | u32 version 1 | f64 pitch | f64 timing |
    f64 level | u64 epoch (40 bytes); version 2, of a modification that is on several tracks (a shared copy), goes on with u32 count |
    count x (u32 the track's place | u32 length | its name, UTF-8 | f64 pitch | f64 timing | f64 level | u64 epoch). 'harmony' is
    in the record's harmony blob, so that an older Nazori goes on reading this one. */
struct TrackMix
{
    double pitch = 1.0, timing = 1.0, level = 1.0;
    uint64_t epoch = 0;                 // when it was set (larger = later); 0 = never
    harmony::Mode harmony = harmony::Mode::automatic;       // a double, a harmony voice, or found out line by line

    bool sameShares (const TrackMix& o) const noexcept { return pitch == o.pitch && timing == o.timing && level == o.level; }
    bool sameMix (const TrackMix& o) const noexcept { return sameShares (o) && harmony == o.harmony; }
    bool isFull() const noexcept { return sameShares (TrackMix()); }
    /** Every share inside 0 .. 1; one that is not finite is 1. */
    TrackMix clamped() const noexcept;
    /** The document's parameters as this track takes them. */
    Params applyTo (Params) const noexcept;
    bool operator== (const TrackMix& o) const noexcept { return sameMix (o) && epoch == o.epoch; }
    bool operator!= (const TrackMix& o) const noexcept { return ! operator== (o); }
};

/** The mix of one of the tracks a modification is on. */
struct NamedTrackMix
{
    std::string track;                  // its name
    uint32_t order = 0;                 // its place among the tracks
    TrackMix mix;
    bool singsHarmony = false;          // (in the harmony blob) it was found to sing a harmony

    bool operator== (const NamedTrackMix& o) const noexcept
    {
        return track == o.track && order == o.order && mix == o.mix && singsHarmony == o.singsHarmony;
    }
};

/** The mix blob (empty when never set: epoch 0 and every share 1, in 'tracks' too). */
std::vector<uint8_t> writeTrackMix (const TrackMix&, const std::vector<NamedTrackMix>& tracks = {});
/** Strictly bounds-checked; an empty input is "never set" (true). False (out default, tracks empty) on any problem. */
bool readTrackMix (const uint8_t* data, size_t size, TrackMix& out, std::vector<NamedTrackMix>* tracks = nullptr);

/** The keys of the song, in song time (docs/harmony.md): found from its notes, or set by hand. */
struct SongKeys
{
    harmony::KeyMap map;                // empty: not known (or no music: every line is a double or neither)
    bool byHand = false;
    uint64_t epoch = 0;                 // when it was set by hand, or given back to the search (larger = later); 0 = never

    bool operator== (const SongKeys& o) const noexcept { return map == o.map && byHand == o.byHand && epoch == o.epoch; }
    bool operator!= (const SongKeys& o) const noexcept { return ! operator== (o); }
};

/** The harmony blob of a record: "NZHM" | u32 version 1 | u8 mode of the track | u8 1 = the track was found to sing a harmony |
    u32 count | count x (u32 the track's place | u32 length | its name | u8 mode | u8 as above) for a modification on several tracks
    (then these count, not the ones before them) | u8 byHand |
    u64 epoch | f64 tuningCents | f64 evidence | u32 spans | spans x (f64 where it starts | u8 scale | u8 minor | u8 the next best
    scale, 255 none | f64 margin). Never empty. With it a song that is opened again is corrected as it was at once, before every
    event's notes have been compared again. */
std::vector<uint8_t> writeTrackHarmony (const TrackMix&, bool singsHarmony, const std::vector<NamedTrackMix>& tracks, const SongKeys&);
/** Reads it into 'mix' and into those of 'tracks' (as readTrackMix gave them; a track that is not among them is added). An empty
    input is a record of a build before 1.3: everything a double (true). False when the modes cannot be read: they stay as they are,
    no keys. True without keys when only these are damaged. */
bool readTrackHarmony (const uint8_t* data, size_t size, TrackMix& mix, bool& singsHarmony, std::vector<NamedTrackMix>& tracks,
                       SongKeys& keys);

struct ModificationState
{
    Role role = Role::automatic;
    Params params;
    std::string referenceSourceId;
    std::vector<uint8_t> analysisBlob;
    uint64_t roleEpoch = 0;
    uint64_t documentId = 0;
    std::vector<uint8_t> editsBlob;     // the manual edits (see the top of this file); empty = none
    std::vector<uint8_t> refsBlob;      // the take references bundle; empty = none
    std::vector<uint8_t> scaleBlob;     // (P2) the track's key / scale (writeNoteGridScale); empty = none
    std::vector<uint8_t> mixBlob;       // the track's own share of the correction (writeTrackMix); empty = all of it
    std::vector<uint8_t> harmonyBlob;   // what the track is taken for, and the song's keys (writeTrackHarmony); empty = before 1.3

    bool operator== (const ModificationState& o) const noexcept
    {
        return role == o.role && params == o.params && referenceSourceId == o.referenceSourceId && analysisBlob == o.analysisBlob
            && roleEpoch == o.roleEpoch && documentId == o.documentId && editsBlob == o.editsBlob && refsBlob == o.refsBlob
            && scaleBlob == o.scaleBlob && mixBlob == o.mixBlob && harmonyBlob == o.harmonyBlob;
    }
};

struct ArchiveEntry
{
    std::string modificationId;
    ModificationState state;
};

constexpr uint32_t kArchiveVersion = 1;
constexpr size_t kMaxIdBytes = 64 * 1024;
constexpr size_t kMaxTrackName = 256;       // bytes of a name in the mix blob
constexpr size_t kMaxHarmonyBytes = 256 * 1024;     // of a harmony blob
constexpr uint32_t kMaxKeySpans = 1000;     // in it
constexpr size_t kMaxBlobBytes = 64u * 1024u * 1024u;
constexpr uint32_t kMaxEntries = 1u << 20;

std::vector<uint8_t> writeArchive (const std::vector<ArchiveEntry>& entries);

struct ArchiveReadResult
{
    bool ok = false;                    // false: 'entries' is empty and the caller keeps its defaults
    bool futureVersion = false;         // the data is from a newer Nazori (also ok == false)
    uint32_t version = 0;
    std::vector<ArchiveEntry> entries;
    std::string error;                  // why ok is false
};

ArchiveReadResult readArchive (const uint8_t* data, size_t size) noexcept;

/** One analysis in a record's bundle (see the top of this file). */
struct AnalysisItem
{
    enum Kind : uint8_t { targetTake = 1, referenceWindow = 2 };
    uint8_t kind = targetTake;
    uint64_t takeHash = 0;
    std::vector<uint8_t> blob;          // Analysis::serialise ()

    bool operator== (const AnalysisItem& o) const noexcept
    {
        return kind == o.kind && takeHash == o.takeHash && blob == o.blob;
    }
};

/** Goes up with engine::kAnalysisVersion (1, 2: analyses of older engines). Readers take this version only. */
constexpr uint32_t kAnalysisBundleVersion = 3;
constexpr uint32_t kMaxBundleItems = 4096;

/** The bundle bytes for these items (empty for none). */
std::vector<uint8_t> writeAnalysisBundle (const std::vector<AnalysisItem>& items);
/** Strictly bounds-checked: false (and 'items' empty) on any problem; an empty input is an empty bundle (true). */
bool readAnalysisBundle (const uint8_t* data, size_t size, std::vector<AnalysisItem>& items) noexcept;

/** The largest edits blob a record holds (core/edit/EditCodec.h kMaxBlobBytes). */
constexpr size_t kMaxEditsBlobBytes = size_t (16) << 20;

/** One take's frozen references in a record's take references bundle (see the top of this file). */
struct TakeRefsItem
{
    uint64_t key = 0;                   // the take's non-edit inputs (the shell's key)
    std::vector<uint8_t> blob;          // RenderRefs::serialise ()

    bool operator== (const TakeRefsItem& o) const noexcept { return key == o.key && blob == o.blob; }
};

constexpr uint32_t kTakeRefsBundleVersion = 1;
constexpr uint32_t kMaxTakeRefsItems = 4096;

/** The bundle bytes for these items (empty for none; items with an empty or oversized blob are left out). */
std::vector<uint8_t> writeTakeRefsBundle (const std::vector<TakeRefsItem>& items);
/** Strictly bounds-checked: false (and 'items' empty) on any problem; an empty input is an empty bundle (true). */
bool readTakeRefsBundle (const uint8_t* data, size_t size, std::vector<TakeRefsItem>& items) noexcept;

/** FNV-1a, 32 and 64 bit (the archive checksum and the shell's job hashes). */
uint32_t fnv1a32 (const void* data, size_t size, uint32_t seed = 2166136261u) noexcept;

class Hash64
{
public:
    Hash64& add (const void* data, size_t size) noexcept;
    Hash64& add (double v) noexcept;
    Hash64& add (int64_t v) noexcept;
    Hash64& add (uint64_t v) noexcept;
    Hash64& add (int v) noexcept { return add ((int64_t) v); }
    Hash64& add (const std::string& s) noexcept;
    Hash64& add (const Params& p) noexcept;
    uint64_t get() const noexcept { return h == 0 ? 1 : h; }   // never 0 (0 means "no hash" in the shell)

private:
    uint64_t h = 1469598103934665603ull;
};

} // namespace nazori
