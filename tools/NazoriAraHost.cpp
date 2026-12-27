// Console ARA host on JUCE's ARA hosting classes (juce_ARAHosting.h), for testing Nazori without a DAW.
//
// usage: NazoriAraHost Nazori.vst3 spec.txt            an ARA document as described in spec.txt
//        NazoriAraHost --plain Nazori.vst3 in.wav out.wav [--block N] [--random] [--double] [--editor]
//                                                        the plug-in NOT bound to ARA (an ordinary insert)
//
// spec.txt, one directive per line ('#' starts a comment):
//   rate R                  playback (song) sample rate the renderers are prepared at (48000)
//   block N                 maximum block size (512);  random-blocks 0|1 (1: sizes 1..N in every pass)
//   seed N                  random seed
//   out DIR                 where the WAVs go
//   pad S                   seconds rendered before and after each region (0.5)
//   track NAME ORDER COLOUR a region sequence (COLOUR rrggbb or -); the regions below belong to it
//   region ID FILE SONGSTART [MODSTART DURATION]
//                           an audio source (persistent ID "src:ID") with one modification ("mod:ID") and one
//                           playback region; one plug-in instance per region (as Studio One binds them)
//   split ID OFID SONGSTART MODSTART DURATION
//                           another playback region of OFID's modification (a split event, or a copy that shares
//                           the modification) on the current track, part of the document from the start (and after
//                           every reload)
//   clone ID OFID SONGSTART MODSTART DURATION
//                           the same with a modification of its own ("mod:ID") of OFID's audio source (a piece of a
//                           split event that was made a separate copy)
//   role ID reference|target|automatic   } written with core/Archive and restored in the creation edit cycle
//   param NAME VALUE                     } (NAME = the IDs of DESIGN.md section 7: timingAmount, maxShift ...)
//   edits ID FILE                        } the note editor (DESIGN_edit.md 11.4), in ID's record of that archive:
//   edits-json ID FILE                   } an edits blob (any bytes), TakeEdits JSON in source seconds (encoded as a
//   refs ID FILE                         } format-1 "NZED" blob, revision 1), a take references bundle
//   restore-file PATH       restore these bytes instead (corrupt / future-version archive tests)
//   early-rt 0|1            a real-time pass right after creation, before any work can be finished
//   settle-first 0|1        wait for the background work before the offline pass (default 0: the offline pass
//                           runs at once and has to do the missing work itself)
//   rt 0|1                  a real-time pass after the work is done (1)
//   double 0|1              an offline pass in 64-bit (1)
//   change-role ID ROLE     afterwards: restore an archive that makes ID's track ROLE (the others target when
//                           ROLE = reference), wait, report again
//   roundtrip 0|1           store the archive, build the same document again, restore, render, compare (1)
//   editor 0|1              open the ARA editor view instance's editor for a moment
//   read-fail ID            the host's audio reader fails for this source (readAudioSamples returns false)
//   no-access ID            sample access to this source is not enabled at first ('do access ID 1' does it later)
//   fake-length ID SECONDS  declare this source this long (reads beyond the file give zeros)
//   restore-late 0|1        the archive is restored in an edit cycle of its own, after the one that built the document
//   all-roles 0|1           every event's instance has all three ARA roles (its own editor view: open-editor NAME ID)
//   do ACTION ...           a script: when any 'do' line exists, the actions run in order instead of the fixed passes
//                           above (early-rt / settle-first / rt / double / change-role / roundtrip / editor):
//     do render NAME offline|rt|double            every region, written as <ID>_<NAME>.wav
//     do render-rate NAME offline|rt R            the same at playback rate R (the renderers are prepared again)
//     do render-range NAME offline|rt FROM TO     song seconds [FROM, TO) for every region
//     do parallel-bounce NAME                     an offline pass, every event on a thread of its own, while messages are handled
//     do edit-during-bounce NAME MS               an offline pass on another thread; after MS ms the main thread
//                                                 begins and ends an edit (prints how long beginning took)
//     do settle | do pump MS
//     do editor-cycle LABEL                       the plug-in's editor window opened for a moment and closed (prints
//                                                 EDITOR LABEL size=WxH)
//     do command TEXT...                          NazoriTest_Command (the editor's calls; NAZORI_TEST_HOOKS=1)
//     do wait-done LABEL [TIMEOUT_MS]             poll the plug-in's state every 2 ms until no job is outstanding and
//                                                 no target is at work; prints "DONE LABEL ok since_command_ms ..."
//                                                 (the time from the last 'do command', e.g. a knob change, to the
//                                                 corrected audio being published)
//     do state LABEL | do headtail LABEL | do reads LABEL | do store LABEL [FILE]   (FILE: the archive's bytes too;
//                                                 STORE prints edits=ID:ok|newer|corrupt|none:notes:areas:bytes,
//                                                 refs=ID:items and p2=ID:format:p1reader:scaletype:key:tuning:epoch
//                                                 per record)
//     do render-swap NAME ID TRACK N AT CMD...    region ID alone in real time (fixed blocks); at the first block from
//                                                 song second AT the plug-in command CMD runs and the host waits until
//                                                 the event's new audio is published, then the same pass goes on (the
//                                                 swap crossfade); prints "SWAP NAME at_sample=..."
//     do wait-edit LABEL TRACK N [TIMEOUT_MS]     the note editor: until the event's audio for its current edits is
//     do wait-consolidated LABEL TRACK N [TO]     published (a region patch or a full render / the consolidated full
//                                                 render); prints "EDITDONE LABEL ok=... waited_ms=... <edit-state>"
//     do add-shared NEWID OFID TRACK SONGSTART    a new event that shares OFID's audio modification (Ctrl-drag copy),
//                                                 on track TRACK, with its own renderer instance
//     do move ID TRACK                            the event moves to another track
//     do move-together TRACK ID...                events moved to another track, all in one edit cycle
//     do begin-edit | do end-edit                 the lines between them are one edit cycle (a host that replaces an event)
//     do deactivate ID 1|0                        its modification and source go into / come back from undo history
//     do restore-param NAME VALUE                 a partial restore (paste) of every event with this parameter
//     do paste-archive FILE DOCID OLDID=NEWID ...  entries of a stored song (do store LABEL FILE) restored onto events of this
//                                                 one, as a paste does; DOCID 0: as stored, else as from the song DOCID
//     do reload LABEL [reverse] [placed] [ID=FILE ...]     store the archive, close the document, build it again ('placed': the
//                                                 events where 'place', 'shift' and 'move' put them, without the removed
//                                                 ones, else where the spec has them; the
//                                                 sources ID now play FILE: same persistent ID, other audio;
//                                                 'reverse': the playback regions are created in the reverse order,
//                                                 so a modification lists its regions in another order) and
//                                                 restore the archive while loading; prints "RELOAD LABEL ..."
//     do notified LABEL                           what the plug-in told the host so far (this document)
//     do place ID SONGSTART MODSTART DUR [PLAYDUR]   the event trimmed / moved in one edit cycle
//     do shift DELTA ID...                        events moved by DELTA seconds, all in one edit cycle
//     do cycle [N] [GAP_MS] [meet]                N empty edit cycles (an edit of something else in the song); prints
//                                                 "CYCLE n= max_ms= mean_ms="; meet: each begins when the player's next block does
//     do access ID 0|1                            the source's sample access taken away / given back
//     do remove ID [destroy] [late] [history]     the event deleted: its modification stays for the undo history (or goes
//                                                 too: destroy), its instance goes before the graph edit (or after: late);
//                                                 history: its modification and source are deactivated, as hosts do
//     do undelete ID [TRACK]                      the host's undo of that: a new event of the same modification at its place
//     do add ID FILE TRACK SONGSTART MODSTART DUR  one more event with its own source and instance
//     do duplicate-track FROM TO                  the events of FROM copied onto TO in one edit cycle, each with a clone of its
//                                                 modification ("mod:ID'"); they are part of the state, not of the renders
//     do remove-track NAME | do add-track NAME ORDER   an empty track goes (some hosts keep no empty ones) / a new one
//     do play-start NAME FROM TO [BLOCK] [SPEED]  a thread plays every event in real time (x SPEED), block by block, while
//                                                 the next lines run; then
//     do play-wait | do play-stop                 to the end of the range / stop now: writes <ID>_<NAME>.wav (the range) and
//                                                 times_<NAME>.csv (N lines: NAZORI_HOST_BESIDE; B / C lines: each block's / edit cycle's begin and
//                                                 end in ms; U lines: each block's CPU time in ms),
//                                                 prints "PLAY NAME blocks= late= max_block_ms= mean_block_ms= from="
//     do where LABEL                              where the player is: "WHERE LABEL song= ms="
//     do first-sound LABEL TIMEOUT_MS             one real-time block at the loudest place of every event, again and
//                                                 again, until each gives sound: "SOUND LABEL silent=N ID:MS,..." (ms
//                                                 since the last command or edit)
//     do panel NAME [W H]     the host gives that window this size and keeps it, whatever size the plug-in asks for (no size: it
//                             follows the plug-in again)
//     do open-editor NAME [ID] | do close-editor NAME   the editor window of the document's editor instance / of ID's own
//                                                 (all-roles), off the screen and without taking the keyboard focus
//     do select-in-host EDITORID|- ID             the host selects event ID (the editor view of that instance is told)
//     do click-event NAME ID|-                    a click on event ID as Studio One 7 takes it (measured 2026-12-25; needs
//                                                 all-roles): every editor view is told the selection, the open window NAME is
//                                                 closed, the views are told again, and the window of ID's own instance opens
//                                                 as NAME (its view had the selection before). '-': a click on empty space
//                                                 (an empty selection, the window closes)
//     do cursor SECONDS [MS]                      the host is stopped with its cursor there: its blocks go on (Studio One does
//                                                 so), not playing, for MS ms (100), the message loop running between them
//     do play-requests LABEL                      what the plug-in asked the host's transport for so far:
//                                                 "PLAYREQ LABEL n= last= starts= stops="
//     do time LABEL | do mem LABEL                "TIME LABEL ms=" since the script began / "MEM LABEL private_mb=" (Windows)
// A script's end prints "CLOSE ms=" (how long closing the document took).
//
// Writes <out>/<ID>_<pass>.wav (32-bit float at the playback rate, song samples from round(start*R) - round(pad*R)
// to round(end*R) + round(pad*R)) and prints lines "INFO ..." and one "RESULT key=value ...".
#ifndef _CRT_SECURE_NO_WARNINGS
 #define _CRT_SECURE_NO_WARNINGS        // std::getenv of the test variables (no _dupenv_s needed in a test host)
#endif
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "../core/Archive.h"
#include "../core/edit/EditCodec.h"

#include <chrono>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>

using namespace juce;

#if JUCE_WINDOWS
extern "C" __declspec (dllimport) int __stdcall K32GetProcessMemoryInfo (void*, void*, unsigned long);
extern "C" __declspec (dllimport) void* __stdcall GetCurrentProcess();
struct HWND__;
extern "C" __declspec (dllimport) unsigned long __stdcall GetCurrentThreadId();
extern "C" __declspec (dllimport) unsigned long __stdcall GetWindowThreadProcessId (HWND__*, unsigned long*);
extern "C" __declspec (dllimport) HWND__* __stdcall SetFocus (HWND__*);
extern "C" __declspec (dllimport) void* __stdcall SetWindowsHookExW (int, __int64 (__stdcall*) (int, unsigned __int64, __int64), void*, unsigned long);
extern "C" __declspec (dllimport) __int64 __stdcall CallNextHookEx (void*, int, unsigned __int64, __int64);
extern "C" __declspec (dllimport) void* __stdcall GetCurrentThread();
extern "C" __declspec (dllimport) int __stdcall QueryThreadCycleTime (void*, unsigned __int64*);
#elif JUCE_MAC
 #include <mach/mach.h>
 #include <time.h>
#endif

/** This process's private memory in bytes ('do mem'); -1: unknown. */
static int64 privateBytes()
{
   #if JUCE_WINDOWS
    struct Counters         // PROCESS_MEMORY_COUNTERS_EX (psapi.h)
    {
        unsigned long cb, pageFaults;
        size_t peakWorkingSet, workingSet, peakPaged, paged, peakNonPaged, nonPaged, pagefile, peakPagefile, privateUsage;
    } c {};
    c.cb = sizeof (c);
    if (K32GetProcessMemoryInfo (GetCurrentProcess(), &c, sizeof (c)) != 0)
        return (int64) c.privateUsage;
   #elif JUCE_MAC
    task_vm_info_data_t info {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) == KERN_SUCCESS)
        return (int64) info.phys_footprint;
   #endif
    return -1;
}

/** The processor cycles this thread has used so far (0: unknown). A clock also counts the time in which another program had
    the processor; on a busy machine that is most of what a slow block took. */
static int64 threadCycles()
{
   #if JUCE_WINDOWS
    unsigned __int64 c = 0;
    if (QueryThreadCycleTime (GetCurrentThread(), &c) != 0)
        return (int64) c;
   #elif JUCE_MAC
    return (int64) clock_gettime_nsec_np (CLOCK_THREAD_CPUTIME_ID);     // (ns: the callers count what they get per ms)
   #endif
    return 0;
}

static std::mutex sayMutex;             // the player thread's lines and the script's
static void say (const String& s) { const std::lock_guard<std::mutex> l (sayMutex); std::cout << s.toStdString() << std::endl; }

namespace
{
const char* const kArchiveId = "com.osamuyuu.nazori.aradocumentarchive.1";

//==============================================================================
struct SourceData
{
    String id;
    std::string persistentId, name;
    AudioBuffer<float> audio;
    double rate = 0.0;
    bool readFail = false;              // the reader fails for this source
    int64 declaredLength = -1;          // sample count told to the plug-in (-1: the file's)
    std::atomic<int64> reads { 0 };     // readAudioSamples calls for this source
    int64 length() const { return declaredLength >= 0 ? declaredLength : (int64) audio.getNumSamples(); }
};

/** Reads from the WAVs loaded in memory; any thread. */
class AudioAccess final : public ARA::Host::AudioAccessControllerInterface
{
public:
    ~AudioAccess() override { if (std::getenv ("NAZORI_HOST_TRACE") != nullptr) std::cout << "TRACE audio access controller deleted (readers left " << readers.size() << ")" << std::endl; }
    struct Reader { SourceData* src; bool use64; };
    using SourceConv = ARAHostModel::ConversionFunctions<SourceData*, ARA::ARAAudioSourceHostRef>;
    using ReaderConv = ARAHostModel::ConversionFunctions<Reader*, ARA::ARAAudioReaderHostRef>;

    ARA::ARAAudioReaderHostRef createAudioReaderForSource (ARA::ARAAudioSourceHostRef s, bool use64) noexcept override
    {
        auto r = std::make_unique<Reader> (Reader { SourceConv::fromHostRef (s), use64 });
        auto ref = ReaderConv::toHostRef (r.get());
        const std::lock_guard<std::mutex> l (m);
        readers.emplace (r.get(), std::move (r));
        ++created;
        return ref;
    }

    bool readAudioSamples (ARA::ARAAudioReaderHostRef ref, ARA::ARASamplePosition pos, ARA::ARASampleCount n,
                           void* const* buffers) noexcept override
    {
        auto* r = ReaderConv::fromHostRef (ref);
        const auto& a = r->src->audio;
        reads.fetch_add (1);
        r->src->reads.fetch_add (1);
        if (r->src->readFail)
            return false;
        for (int c = 0; c < a.getNumChannels(); ++c)
            for (ARA::ARASampleCount i = 0; i < n; ++i)
            {
                const auto k = pos + i;
                const float v = (k >= 0 && k < a.getNumSamples()) ? a.getSample (c, (int) k) : 0.0f;
                if (r->use64)
                    static_cast<double*> (buffers[c])[i] = v;
                else
                    static_cast<float*> (buffers[c])[i] = v;
            }
        return true;
    }

    void destroyAudioReader (ARA::ARAAudioReaderHostRef ref) noexcept override
    {
        const std::lock_guard<std::mutex> l (m);
        readers.erase (ReaderConv::fromHostRef (ref));
        ++destroyed;
    }

    std::mutex m;
    std::map<Reader*, std::unique_ptr<Reader>> readers;
    int created = 0, destroyed = 0;
    std::atomic<int64> reads { 0 };
};

class Archiving final : public ARA::Host::ArchivingControllerInterface
{
public:
    using ReaderConv = ARAHostModel::ConversionFunctions<MemoryBlock*, ARA::ARAArchiveReaderHostRef>;
    using WriterConv = ARAHostModel::ConversionFunctions<MemoryOutputStream*, ARA::ARAArchiveWriterHostRef>;

    ARA::ARASize getArchiveSize (ARA::ARAArchiveReaderHostRef r) noexcept override
    {
        return (ARA::ARASize) ReaderConv::fromHostRef (r)->getSize();
    }
    bool readBytesFromArchive (ARA::ARAArchiveReaderHostRef r, ARA::ARASize pos, ARA::ARASize len, ARA::ARAByte* buf) noexcept override
    {
        auto* mb = ReaderConv::fromHostRef (r);
        if (pos + len > mb->getSize())
            return false;
        std::memcpy (buf, addBytesToPointer (mb->getData(), pos), len);
        return true;
    }
    bool writeBytesToArchive (ARA::ARAArchiveWriterHostRef w, ARA::ARASize pos, ARA::ARASize len, const ARA::ARAByte* buf) noexcept override
    {
        auto* out = WriterConv::fromHostRef (w);
        return out->setPosition ((int64) pos) && out->write (buf, len);
    }
    void notifyDocumentArchivingProgress (float) noexcept override { ++archivingProgress; }
    void notifyDocumentUnarchivingProgress (float) noexcept override { ++unarchivingProgress; }
    ARA::ARAPersistentID getDocumentArchiveID (ARA::ARAArchiveReaderHostRef) noexcept override { return kArchiveId; }

    int archivingProgress = 0, unarchivingProgress = 0;
};

class ContentAccess final : public ARA::Host::ContentAccessControllerInterface
{
public:
    bool isMusicalContextContentAvailable (ARA::ARAMusicalContextHostRef, ARA::ARAContentType) noexcept override { return false; }
    ARA::ARAContentGrade getMusicalContextContentGrade (ARA::ARAMusicalContextHostRef, ARA::ARAContentType) noexcept override { return 0; }
    ARA::ARAContentReaderHostRef createMusicalContextContentReader (ARA::ARAMusicalContextHostRef, ARA::ARAContentType,
                                                                    const ARA::ARAContentTimeRange*) noexcept override { return nullptr; }
    bool isAudioSourceContentAvailable (ARA::ARAAudioSourceHostRef, ARA::ARAContentType) noexcept override { return false; }
    ARA::ARAContentGrade getAudioSourceContentGrade (ARA::ARAAudioSourceHostRef, ARA::ARAContentType) noexcept override { return 0; }
    ARA::ARAContentReaderHostRef createAudioSourceContentReader (ARA::ARAAudioSourceHostRef, ARA::ARAContentType,
                                                                 const ARA::ARAContentTimeRange*) noexcept override { return nullptr; }
    ARA::ARAInt32 getContentReaderEventCount (ARA::ARAContentReaderHostRef) noexcept override { return 0; }
    const void* getContentReaderDataForEvent (ARA::ARAContentReaderHostRef, ARA::ARAInt32) noexcept override { return nullptr; }
    void destroyContentReader (ARA::ARAContentReaderHostRef) noexcept override {}
};

/** Records what the plug-in tells the host and checks the progress rules (balanced, ascending). */
class ModelUpdates final : public ARA::Host::ModelUpdateControllerInterface
{
public:
    void notifyAudioSourceAnalysisProgress (ARA::ARAAudioSourceHostRef s, ARA::ARAAnalysisProgressState state, float value) noexcept override
    {
        auto& p = progress[(void*) s];
        lastActivityMs = Time::getMillisecondCounterHiRes();
        if (state == ARA::kARAAnalysisProgressStarted)
        {
            if (p.open) ++violations;
            p.open = true;
            p.last = value;
            ++started;
        }
        else if (state == ARA::kARAAnalysisProgressUpdated)
        {
            if (! p.open || value + 1.0e-6f < p.last) ++violations;
            p.last = value;
            ++updated;
        }
        else
        {
            if (! p.open) ++violations;
            p.open = false;
            ++completed;
        }
    }
    void notifyAudioSourceContentChanged (ARA::ARAAudioSourceHostRef, const ARA::ARAContentTimeRange*, ARA::ContentUpdateScopes) noexcept override
    {
        ++sourceChanged;
    }
    void notifyAudioModificationContentChanged (ARA::ARAAudioModificationHostRef, const ARA::ARAContentTimeRange*,
                                                ARA::ContentUpdateScopes scopes) noexcept override
    {
        // samples affected: a role / parameter change of the stored state; nothing affected: the stored analyses
        // changed (DESIGN.md 8), nothing that plays
        if (scopes.affectSamples())
            ++modificationChanged;
        else
            ++modificationDataChanged;
        lastActivityMs = Time::getMillisecondCounterHiRes();
    }
    void notifyPlaybackRegionContentChanged (ARA::ARAPlaybackRegionHostRef, const ARA::ARAContentTimeRange*, ARA::ContentUpdateScopes) noexcept override
    {
        ++regionChanged;
        lastActivityMs = Time::getMillisecondCounterHiRes();
    }
    void notifyDocumentDataChanged() noexcept override {}

    bool anyOpen() const
    {
        for (const auto& [k, p] : progress)
            if (p.open)
                return true;
        return false;
    }

    struct P { bool open = false; float last = 0.0f; };
    std::map<void*, P> progress;
    int started = 0, updated = 0, completed = 0, violations = 0;
    int sourceChanged = 0, modificationChanged = 0, modificationDataChanged = 0, regionChanged = 0;
    double lastActivityMs = 0.0;
};

class Playback final : public ARA::Host::PlaybackControllerInterface
{
public:
    void requestStartPlayback() noexcept override { ++starts; }
    void requestStopPlayback() noexcept override { ++stops; }
    void requestSetPlaybackPosition (ARA::ARATimePosition t) noexcept override { ++requests; requested = t; }
    void requestSetCycleRange (ARA::ARATimePosition, ARA::ARATimeDuration) noexcept override {}
    void requestEnableCycle (bool) noexcept override {}
    static inline int requests = 0, starts = 0, stops = 0;      // (message thread; 'do play-requests')
    static inline double requested = -1.0;
};

struct PlayHead final : public AudioPlayHead
{
    Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setTimeInSamples (pos);
        p.setTimeInSeconds ((double) pos / rate);
        p.setIsPlaying (playing);
        return p;
    }
    int64 pos = 0;
    bool playing = true;
    double rate = 48000.0;
};

//==============================================================================
struct TrackSpec { String name; int order = 0; bool hasColour = false; ARA::ARAColor colour {}; };
struct RegionSpec
{
    String id;
    File file;
    int track = 0;
    double songStart = 0.0, modStart = 0.0, duration = -1.0;
    String shareOf;         // 'split': plays the audio modification of this region (no source / modification of its own)
    bool ownModification = false;       // 'clone': ... only its source
};

struct Spec
{
    double rate = 48000.0;
    int block = 512;
    bool randomBlocks = false;
    uint32 seed = 1234;
    File out;
    double pad = 0.5;
    std::vector<TrackSpec> tracks;
    std::vector<RegionSpec> regions;
    std::map<String, nazori::Role> roles;
    std::map<String, double> params;
    File restoreFile;
    bool earlyRt = false, settleFirst = false, rt = true, dbl = true, roundtrip = true, editor = false;
    String changeRoleId;
    nazori::Role changeRole = nazori::Role::reference;
    std::set<String> readFail, noAccess;
    std::map<String, double> fakeLength;
    std::vector<StringArray> actions;
    // the note editor: an edits blob / take references bundle in a modification's archive record
    std::map<String, std::vector<uint8_t>> editsBlobs, refsBlobs;
    bool restoreLate = false;       // the archive is restored in an edit cycle of its own, after the one that created the graph
    bool allRoles = false;
};

bool parseRole (const String& s, nazori::Role& r)
{
    if (s == "reference") { r = nazori::Role::reference; return true; }
    if (s == "target")    { r = nazori::Role::target; return true; }
    if (s == "automatic") { r = nazori::Role::automatic; return true; }
    return false;
}

bool parseSpec (const File& f, Spec& spec, String& error)
{
    StringArray lines;
    f.readLines (lines);
    for (auto line : lines)
    {
        line = line.upToFirstOccurrenceOf ("#", false, false).trim();
        if (line.isEmpty())
            continue;
        StringArray t;
        t.addTokens (line, " \t", "\"");
        t.removeEmptyStrings();
        for (auto& s : t)
            s = s.unquoted();
        const auto& k = t[0];
        if (k == "rate") spec.rate = t[1].getDoubleValue();
        else if (k == "block") spec.block = jmax (1, t[1].getIntValue());
        else if (k == "random-blocks") spec.randomBlocks = t[1].getIntValue() != 0;
        else if (k == "seed") spec.seed = (uint32) t[1].getLargeIntValue();
        else if (k == "out") spec.out = File (t[1]);
        else if (k == "pad") spec.pad = t[1].getDoubleValue();
        else if (k == "track")
        {
            TrackSpec ts;
            ts.name = t[1];
            ts.order = t[2].getIntValue();
            if (t.size() > 3 && t[3] != "-")
            {
                const auto rgb = (uint32) t[3].getHexValue32();
                ts.hasColour = true;
                ts.colour = { (float) ((rgb >> 16) & 255) / 255.0f, (float) ((rgb >> 8) & 255) / 255.0f, (float) (rgb & 255) / 255.0f };
            }
            spec.tracks.push_back (ts);
        }
        else if (k == "region")
        {
            if (spec.tracks.empty()) { error = "region before any track"; return false; }
            RegionSpec r;
            r.id = t[1];
            r.file = File (t[2]);
            r.track = (int) spec.tracks.size() - 1;
            r.songStart = t[3].getDoubleValue();
            if (t.size() > 5)
            {
                r.modStart = t[4].getDoubleValue();
                r.duration = t[5].getDoubleValue();
            }
            spec.regions.push_back (r);
        }
        else if (k == "split" || k == "clone")
        {
            // split NEWID OFID SONGSTART MODSTART DURATION: another event of OFID's audio modification (a split or a
            // copy that shares the modification), on the current track, part of the document from the start
            if (spec.tracks.empty() || t.size() < 6) { error = "split: before any track, or too few values"; return false; }
            RegionSpec r;
            r.id = t[1];
            r.shareOf = t[2];
            r.ownModification = k == "clone";
            for (const auto& o : spec.regions)
                if (o.id == r.shareOf && o.shareOf.isEmpty())
                    r.file = o.file;
            if (r.file == File()) { error = "split: no region " + t[2] + " with a modification of its own"; return false; }
            r.track = (int) spec.tracks.size() - 1;
            r.songStart = t[3].getDoubleValue();
            r.modStart = t[4].getDoubleValue();
            r.duration = t[5].getDoubleValue();
            spec.regions.push_back (r);
        }
        else if (k == "role")
        {
            nazori::Role r;
            if (! parseRole (t[2], r)) { error = "bad role " + t[2]; return false; }
            spec.roles[t[1]] = r;
        }
        else if (k == "param") spec.params[t[1]] = t[2].getDoubleValue();
        else if (k == "edits" || k == "refs" || k == "edits-json")
        {
            // the note editor (DESIGN_edit.md 11.4): edits ID FILE (an edits blob, any bytes: corrupt / newer-format
            // tests), edits-json ID FILE (TakeEdits JSON in SOURCE seconds, encoded here as a format-1 "NZED" blob,
            // revision 1), refs ID FILE (a take references bundle): put into ID's record of the initial archive
            MemoryBlock mb;
            if (t.size() < 3 || ! File (t[2]).loadFileAsData (mb)) { error = k + ": cannot read " + t[2]; return false; }
            std::vector<uint8_t> bytes (static_cast<const uint8_t*> (mb.getData()), static_cast<const uint8_t*> (mb.getData()) + mb.getSize());
            if (k == "edits-json")
            {
                nazori::edit::StoredEdits st;
                std::string why;
                if (! nazori::edit::fromJson (std::string (bytes.begin(), bytes.end()), st.edits, &why))
                {
                    error = "edits-json: " + String (why);
                    return false;
                }
                st.edits = st.edits.canonical();
                st.revision = 1;
                bytes = nazori::edit::encodeBlob (st);
            }
            (k == "refs" ? spec.refsBlobs : spec.editsBlobs)[t[1]] = std::move (bytes);
        }
        else if (k == "restore-file") spec.restoreFile = File (t[1]);
        else if (k == "restore-late") spec.restoreLate = t[1].getIntValue() != 0;
        else if (k == "all-roles") spec.allRoles = t[1].getIntValue() != 0;     // every event instance: all three roles
        else if (k == "early-rt") spec.earlyRt = t[1].getIntValue() != 0;
        else if (k == "settle-first") spec.settleFirst = t[1].getIntValue() != 0;
        else if (k == "rt") spec.rt = t[1].getIntValue() != 0;
        else if (k == "double") spec.dbl = t[1].getIntValue() != 0;
        else if (k == "roundtrip") spec.roundtrip = t[1].getIntValue() != 0;
        else if (k == "editor") spec.editor = t[1].getIntValue() != 0;
        else if (k == "read-fail") spec.readFail.insert (t[1]);
        else if (k == "no-access") spec.noAccess.insert (t[1]);
        else if (k == "fake-length") spec.fakeLength[t[1]] = t[2].getDoubleValue();
        else if (k == "do")
        {
            StringArray a (t);
            a.remove (0);
            spec.actions.push_back (a);
        }

        else if (k == "change-role")
        {
            spec.changeRoleId = t[1];
            if (! parseRole (t[2], spec.changeRole)) { error = "bad role " + t[2]; return false; }
        }
        else { error = "unknown directive " + k; return false; }
    }
    if (spec.regions.empty()) { error = "no regions"; return false; }
    return true;
}

//==============================================================================
/** One ARA document with the spec's model graph, its plug-in instances and their renderers. */
struct Document
{
    struct Region
    {
        RegionSpec spec;
        SourceData* source = nullptr;
        size_t sourceIndex = 0;
        std::string modId;
        std::unique_ptr<ARAHostModel::AudioModification> mod;      // null for a region that shares another's
        ARAHostModel::AudioModification* modRef = nullptr;         // the modification it plays
        std::unique_ptr<ARAHostModel::PlaybackRegion> region;
        ARA::ARAPlaybackRegionProperties props {};
        std::unique_ptr<AudioPluginInstance> inst;
        ARAHostModel::PlaybackRendererInterface renderer;
        ARAHostModel::PlugInExtensionInstance extension;
        PlayHead playHead;
        int numChannels = 2;
        bool prepared = false;
        double preparedRate = 0.0;
        AudioProcessor::ProcessingPrecision precision = AudioProcessor::singlePrecision;

        /** Gives the region back, then lets the renderer go: the destructor of JUCE 9.0.6's PlaybackRegionRegistry would
            erase its map entries while it walks through them (a read of freed memory when it still holds a region). */
        void dropRenderer()
        {
            if (inst != nullptr && region != nullptr)
                renderer.remove (*region);
            renderer = {};
        }
    };
    struct Seq
    {
        std::string name;
        std::unique_ptr<ARAHostModel::RegionSequence> seq;
    };

    AudioAccess* audio = nullptr;
    Archiving* archiving = nullptr;
    ModelUpdates* updates = nullptr;
    std::unique_ptr<ARAHostDocumentController> dc;
    std::unique_ptr<ARAHostModel::MusicalContext> context;
    std::vector<Seq> seqs;
    std::vector<std::unique_ptr<ARAHostModel::AudioSource>> sources;
    std::vector<std::unique_ptr<Region>> regions;
    std::unique_ptr<AudioPluginInstance> editorInstance;
    ARAHostModel::PlugInExtensionInstance editorExtension;

    /** A thread that plays every event in real time (all renderers, block by block), as a DAW's audio engine does. */
    struct Player
    {
        std::thread th;
        std::atomic<bool> stop { false };
        std::atomic<int64> pos { 0 };
        std::atomic<double> due { 0.0 };                    // when the next block is due (ms)
        int64 from = 0, to = 0;
        double rate = 48000.0, speed = 1.0, maxMs = 0.0, sumMs = 0.0;
        int block = 512;
        std::vector<std::array<double, 3>> times;
        std::vector<int64> cycles;                          // the CPU time of each block
        double cyclesPerMs = 0.0;
        std::thread beside;                                 // NAZORI_HOST_BESIDE: a fixed piece of arithmetic once per block, on its own thread
        std::atomic<bool> besideStop { false };
        std::vector<double> pieces;                         // its CPU times (ms)
        int64 blocks = 0, late = 0;
        std::map<String, AudioBuffer<float>> outs;
        String name;
    };
    std::mutex playMutex;                                   // the player's block vs. changes of 'regions'
    std::unique_ptr<Player> player;
    std::vector<std::unique_ptr<Region>> graveyard;         // removed events (their modification stays: undo history)
    struct Clone                                            // 'do duplicate-track' (JUCE's classes cannot clone)
    {
        std::string modId;
        ARA::ARAAudioModificationRef mod = nullptr;
        ARA::ARAPlaybackRegionRef region = nullptr;
    };
    std::vector<std::unique_ptr<Clone>> clones;
    std::map<String, std::unique_ptr<AudioProcessorEditor>> editors;
    struct Panel : ComponentListener                        // 'do panel': a window whose size is the host's alone
    {
        Panel (Component& c, int w, int h) : window (c), width (w), height (h) { window.setSize (w, h); window.addComponentListener (this); }
        ~Panel() override { window.removeComponentListener (this); }
        void componentMovedOrResized (Component&, bool, bool resized) override { if (resized) window.setSize (width, height); }
        Component& window;
        const int width, height;
    };
    std::map<String, std::unique_ptr<Panel>> panels;

    void closeEditor (const String& name) { panels.erase (name); editors.erase (name); }

    void stopPlayer()
    {
        if (player != nullptr)
        {
            player->stop.store (true);
            if (player->th.joinable())
                player->th.join();
            player->besideStop.store (true);
            if (player->beside.joinable())
                player->beside.join();
        }
    }

    ~Document()
    {
        // Order: the renderers give back their regions and go; then the graph; then the document controller; the
        // editor instance last: JUCE's ARA factory wrapper does not keep the VST3 module loaded, an instance does, so
        // deleting every instance first can unload the plug-in while its document controller still exists.
        auto trace = [] (const char* what) { if (std::getenv ("NAZORI_HOST_TRACE") != nullptr) std::cout << "TRACE " << what << std::endl; };
        stopPlayer();
        panels.clear();
        editors.clear();
        for (auto& r : regions)
        {
            if (r->inst != nullptr && r->prepared)
                r->inst->releaseResources();
            r->dropRenderer();
            r->inst.reset();
        }
        trace ("region instances deleted");
        if (dc != nullptr)
        {
            const ARAEditGuard guard (dc->getDocumentController());
            for (auto& c : clones)
            {
                dc->getDocumentController().destroyPlaybackRegion (c->region);
                dc->getDocumentController().destroyAudioModification (c->mod);
            }
            for (auto& r : regions)
                r->region.reset();          // every region first: a modification may be shared by several
            for (auto& r : regions)
                r->mod.reset();
            graveyard.clear();
            for (auto& s : sources)
                s.reset();
            seqs.clear();
            context.reset();
        }
        trace ("graph deleted");
        dc.reset();
        trace ("document controller deleted");
        editorInstance.reset();
        trace ("editor instance deleted");
    }
};

String roleName (nazori::Role r) { return nazori::toString (r); }

/** Pumps the message loop (the plug-in's timers) and lets the plug-in deliver its model updates, as a host does. */
#if JUCE_WINDOWS
/** Says when the keyboard goes from a window of this program to another program: one that brings its window up takes it. */
int64 __stdcall watchKeyboard (int code, uint64 w, int64 l)
{
    struct Sent { int64 lParam; uint64 wParam; unsigned int message; HWND__* window; };             // (CWPSTRUCT)
    const auto& m = *reinterpret_cast<const Sent*> (l);
    if (code >= 0 && m.message == 8 /* WM_KILLFOCUS */
        && GetWindowThreadProcessId (reinterpret_cast<HWND__*> (m.wParam), nullptr) != GetCurrentThreadId())
        say ("INFO keyboard gone");
    return CallNextHookEx (nullptr, code, w, l);
}
#endif

void pump (Document& d, int ms)
{
    const double end = Time::getMillisecondCounterHiRes() + ms;
    do
    {
        MessageManager::getInstance()->runDispatchLoopUntil (5);
        d.dc->getDocumentController().notifyModelUpdates();
    } while (Time::getMillisecondCounterHiRes() < end);
}

/** Until the plug-in reports no open analysis and nothing new for 'quietMs' (bounded). */
double settle (Document& d, int quietMs, int timeoutMs)
{
    const double t0 = Time::getMillisecondCounterHiRes();
    pump (d, 200);
    while (Time::getMillisecondCounterHiRes() - t0 < timeoutMs)
    {
        pump (d, 50);
        const double now = Time::getMillisecondCounterHiRes();
        if (! d.updates->anyOpen() && now - d.updates->lastActivityMs > quietMs)
            break;
    }
    return Time::getMillisecondCounterHiRes() - t0;
}

std::vector<uint8_t> buildArchive (const Spec& spec, const std::map<String, nazori::Role>& roles)
{
    std::vector<nazori::ArchiveEntry> entries;
    nazori::Params p;
    for (const auto& [name, v] : spec.params)
        for (auto id : nazori::kAllParamIds)
            if (name == nazori::paramName (id))
                nazori::setParam (p, id, v);
    for (const auto& r : spec.regions)
    {
        if (r.shareOf.isNotEmpty() && ! r.ownModification)
            continue;               // a split plays another region's modification
        nazori::ArchiveEntry e;
        e.modificationId = ("mod:" + r.id).toStdString();
        const auto it = roles.find (r.id);
        e.state.role = it != roles.end() ? it->second : nazori::Role::automatic;
        e.state.params = p;
        if (const auto eb = spec.editsBlobs.find (r.id); eb != spec.editsBlobs.end())
            e.state.editsBlob = eb->second;
        if (const auto rb = spec.refsBlobs.find (r.id); rb != spec.refsBlobs.end())
            e.state.refsBlob = rb->second;
        entries.push_back (e);
    }
    return nazori::writeArchive (entries);
}

bool restoreBytes (Document& d, const MemoryBlock& bytes)
{
    MemoryBlock copy (bytes);
    return d.dc->getDocumentController().restoreObjectsFromArchive (Archiving::ReaderConv::toHostRef (&copy), nullptr);
}

MemoryBlock storeArchive (Document& d, bool& ok)
{
    MemoryBlock mb;
    {
        MemoryOutputStream out (mb, false);
        ok = d.dc->getDocumentController().storeObjectsToArchive (Archiving::WriterConv::toHostRef (&out), nullptr);
    }
    return mb;
}

/** One plug-in instance bound as the playback renderer of this region (as Studio One binds them). */
bool bindRenderer (Document& d, Document::Region& r, AudioPluginFormatManager& pfm, const PluginDescription& desc,
                   const Spec& spec, String& error)
{
    String err;
    r.inst = pfm.createPluginInstance (desc, spec.rate, spec.block, err);
    if (r.inst == nullptr) { error = "create region instance: " + err; return false; }
    AudioProcessor::BusesLayout layout;
    const auto set = r.numChannels == 1 ? AudioChannelSet::mono() : AudioChannelSet::stereo();
    layout.inputBuses.add (set);
    layout.outputBuses.add (set);
    if (! r.inst->setBusesLayout (layout)) { error = "bus layout"; return false; }
    auto ext = d.dc->bindDocumentToPluginInstance (*r.inst,
                                                   ARA::kARAPlaybackRendererRole | ARA::kARAEditorRendererRole | ARA::kARAEditorViewRole,
                                                   spec.allRoles ? (ARA::kARAPlaybackRendererRole | ARA::kARAEditorRendererRole | ARA::kARAEditorViewRole)
                                                                 : ARA::kARAPlaybackRendererRole);
    r.extension = ext;
    r.renderer = ext.getPlaybackRendererInterface();
    if (! r.renderer.isValid()) { error = "no playback renderer"; return false; }
    r.renderer.add (*r.region);       // while not prepared, as ARA requires
    r.playHead.rate = spec.rate;
    r.inst->setPlayHead (&r.playHead);
    return true;
}

/** Builds the document, restores (archive bytes, optional) in the same edit cycle, binds one instance per region. */
std::unique_ptr<Document> buildDocument (AudioPluginFormatManager& pfm, const PluginDescription& desc, const Spec& spec,
                                         std::vector<std::unique_ptr<SourceData>>& data, const MemoryBlock* restore,
                                         bool& restoreOk, String& error, bool reverseRegions = false)
{
    auto d = std::make_unique<Document>();
    String err;
    d->editorInstance = pfm.createPluginInstance (desc, spec.rate, spec.block, err);
    if (d->editorInstance == nullptr) { error = "create instance: " + err; return nullptr; }

    ARAFactoryWrapper factory;
    bool gotFactory = false;
    createARAFactoryAsync (*d->editorInstance, [&] (ARAFactoryWrapper f) { factory = std::move (f); gotFactory = true; });
    for (int i = 0; i < 500 && ! gotFactory; ++i)
        MessageManager::getInstance()->runDispatchLoopUntil (10);
    if (factory.get() == nullptr) { error = "no ARA factory"; return nullptr; }

    auto audio = std::make_unique<AudioAccess>();
    auto archiving = std::make_unique<Archiving>();
    auto updates = std::make_unique<ModelUpdates>();
    d->audio = audio.get();
    d->archiving = archiving.get();
    d->updates = updates.get();
    d->dc = ARAHostDocumentController::create (std::move (factory), "NazoriAraHost", std::move (audio), std::move (archiving),
                                               std::make_unique<ContentAccess>(), std::move (updates), std::make_unique<Playback>());
    if (d->dc == nullptr) { error = "document controller not created"; return nullptr; }
    auto& dc = d->dc->getDocumentController();

    restoreOk = true;
    if (std::getenv ("NAZORI_HOST_TRACE") != nullptr) say ("TRACE controller created");
    {
        const ARAEditGuard guard (dc);      // one edit cycle: create everything (and restore), as a host loading a song
        auto mcp = ARAHostModel::MusicalContext::getEmptyProperties();
        mcp.name = "Song";
        mcp.orderIndex = 0;
        d->context = std::make_unique<ARAHostModel::MusicalContext> (ARAHostModel::ConversionFunctions<Document*, ARA::ARAMusicalContextHostRef>::toHostRef (d.get()), dc, mcp);

        for (size_t i = 0; i < spec.tracks.size(); ++i)
        {
            Document::Seq s;
            s.name = spec.tracks[i].name.toStdString();
            auto p = ARAHostModel::RegionSequence::getEmptyProperties();
            p.name = s.name.c_str();
            p.orderIndex = spec.tracks[i].order;
            p.musicalContextRef = d->context->getPluginRef();
            p.color = spec.tracks[i].hasColour ? &spec.tracks[i].colour : nullptr;
            s.seq = std::make_unique<ARAHostModel::RegionSequence> (
                ARAHostModel::ConversionFunctions<size_t, ARA::ARARegionSequenceHostRef>::toHostRef (i + 1), dc, p);
            d->seqs.push_back (std::move (s));
        }

        // the sources and modifications in the spec's order, then the playback regions (in the spec's order, or the
        // reverse: a modification lists its regions in creation order, which a host need not keep across a reload)
        for (size_t i = 0; i < spec.regions.size(); ++i)
        {
            const auto& rs = spec.regions[i];
            auto r = std::make_unique<Document::Region>();
            r->spec = rs;
            if (rs.shareOf.isNotEmpty())
            {
                Document::Region* of = nullptr;
                for (auto& o : d->regions)
                    if (o->spec.id == rs.shareOf && o->mod != nullptr)
                        of = o.get();
                if (of == nullptr) { error = "split " + rs.id + ": no region " + rs.shareOf + " before it"; return nullptr; }
                r->source = of->source;
                r->sourceIndex = of->sourceIndex;
                r->numChannels = of->numChannels;
                r->modId = of->modId;
                r->modRef = of->modRef;
            }
            else
            {
                auto* src = data[i].get();
                auto sp = ARAHostModel::AudioSource::getEmptyProperties();
                sp.name = src->name.c_str();
                sp.persistentID = src->persistentId.c_str();
                sp.sampleCount = src->length();
                sp.sampleRate = src->rate;
                sp.channelCount = src->audio.getNumChannels();
                sp.merits64BitSamples = false;
                d->sources.push_back (std::make_unique<ARAHostModel::AudioSource> (AudioAccess::SourceConv::toHostRef (src), dc, sp));
                if (spec.noAccess.count (rs.id) == 0)
                    d->sources.back()->enableAudioSourceSamplesAccess (true);
                r->source = src;
                r->sourceIndex = d->sources.size() - 1;
                r->numChannels = src->audio.getNumChannels();
            }
            if (rs.shareOf.isEmpty() || rs.ownModification)
            {
                r->modId = ("mod:" + rs.id).toStdString();
                auto mp = ARAHostModel::AudioModification::getEmptyProperties();
                mp.persistentID = r->modId.c_str();
                r->mod = std::make_unique<ARAHostModel::AudioModification> (
                    ARAHostModel::ConversionFunctions<Document::Region*, ARA::ARAAudioModificationHostRef>::toHostRef (r.get()),
                    dc, *d->sources[r->sourceIndex], mp);
                r->modRef = r->mod.get();
            }

            const double total = (double) r->source->length() / r->source->rate;
            const double dur = rs.duration > 0.0 ? rs.duration : total - rs.modStart;
            auto pp = ARAHostModel::PlaybackRegion::getEmptyProperties();
            pp.transformationFlags = ARA::kARAPlaybackTransformationNoChanges;
            pp.startInModificationTime = rs.modStart;
            pp.durationInModificationTime = dur;
            pp.startInPlaybackTime = rs.songStart;
            pp.durationInPlaybackTime = dur;
            pp.musicalContextRef = d->context->getPluginRef();
            pp.regionSequenceRef = d->seqs[(size_t) rs.track].seq->getPluginRef();
            pp.name = nullptr;
            pp.color = nullptr;
            r->spec.duration = dur;
            r->props = pp;
            d->regions.push_back (std::move (r));
        }
        for (size_t k = 0; k < d->regions.size(); ++k)
        {
            auto& r = *d->regions[reverseRegions ? d->regions.size() - 1 - k : k];
            r.region = std::make_unique<ARAHostModel::PlaybackRegion> (
                ARAHostModel::ConversionFunctions<Document::Region*, ARA::ARAPlaybackRegionHostRef>::toHostRef (&r),
                dc, *r.modRef, r.props);
        }

        if (std::getenv ("NAZORI_HOST_TRACE") != nullptr) say ("TRACE graph created");
        if (restore != nullptr && ! spec.restoreLate)
            restoreOk = restoreBytes (*d, *restore);
        if (std::getenv ("NAZORI_HOST_TRACE") != nullptr) say ("TRACE restored");
    }
    if (restore != nullptr && spec.restoreLate)
    {
        const ARAEditGuard guard (dc);
        restoreOk = restoreBytes (*d, *restore);
        say ("INFO restored in a second edit cycle");
    }
    if (std::getenv ("NAZORI_HOST_TRACE") != nullptr) say ("TRACE edit cycle ended");

    // one editor view instance for the document, one playback renderer instance per region
    d->editorExtension = d->dc->bindDocumentToPluginInstance (*d->editorInstance,
                                                              ARA::kARAPlaybackRendererRole | ARA::kARAEditorRendererRole | ARA::kARAEditorViewRole,
                                                              ARA::kARAEditorViewRole);
    for (auto& r : d->regions)
        if (! bindRenderer (*d, *r, pfm, desc, spec, error))
            return nullptr;
    return d;
}

struct Range64 { int64 start = 0, end = 0; };

Range64 renderRange (const Document::Region& r, const Spec& spec)
{
    const int64 s = (int64) std::floor (r.spec.songStart * spec.rate + 0.5);
    const int64 e = (int64) std::floor ((r.spec.songStart + r.spec.duration) * spec.rate + 0.5);
    const int64 pad = (int64) std::floor (spec.pad * spec.rate + 0.5);
    return { s - pad, e + pad };
}

/** Renders every region's range (with padding) through its instance; the input is filled with garbage that a
    playback renderer must replace. */
std::vector<AudioBuffer<float>> renderPass (Document& d, const Spec& spec, bool realtime, bool dbl, std::mt19937& rng, double& ms,
                                            const Range64* fixedRange = nullptr)
{
    std::vector<AudioBuffer<float>> outs;
    const double t0 = Time::getMillisecondCounterHiRes();
    if (std::getenv ("NAZORI_HOST_SKIP_RENDER") != nullptr)
        return outs;
    for (auto& rp : d.regions)
    {
        auto& r = *rp;
        const auto precision = dbl ? AudioProcessor::doublePrecision : AudioProcessor::singlePrecision;
        if (! r.prepared || r.precision != precision || r.preparedRate != spec.rate)
        {
            if (r.prepared)
                r.inst->releaseResources();
            r.inst->setProcessingPrecision (precision);
            r.inst->setNonRealtime (! realtime);
            r.inst->prepareToPlay (spec.rate, spec.block);
            r.prepared = true;
            r.precision = precision;
            r.preparedRate = spec.rate;
            r.playHead.rate = spec.rate;
        }
        r.inst->setNonRealtime (! realtime);
        const auto range = fixedRange != nullptr ? *fixedRange : renderRange (r, spec);
        const int len = (int) (range.end - range.start);
        if (std::getenv ("NAZORI_HOST_TRACE") != nullptr) say ("TRACE render " + r.spec.id + (realtime ? " rt" : " offline"));
        AudioBuffer<float> out (r.numChannels, len);
        AudioBuffer<float> bf;
        AudioBuffer<double> bd;
        MidiBuffer midi;
        for (int pos = 0; pos < len;)
        {
            const int n = jmin (len - pos, spec.randomBlocks ? (int) (rng() % (uint32) spec.block) + 1 : spec.block);
            r.playHead.pos = range.start + pos;
            if (dbl)
            {
                bd.setSize (r.numChannels, n, false, false, true);
                for (int c = 0; c < r.numChannels; ++c)
                    FloatVectorOperations::fill (bd.getWritePointer (c), 0.25, n);
                r.inst->processBlock (bd, midi);
                for (int c = 0; c < r.numChannels; ++c)
                    for (int i = 0; i < n; ++i)
                        out.setSample (c, pos + i, (float) bd.getSample (c, i));
            }
            else
            {
                bf.setSize (r.numChannels, n, false, false, true);
                for (int c = 0; c < r.numChannels; ++c)
                    FloatVectorOperations::fill (bf.getWritePointer (c), 0.25f, n);
                r.inst->processBlock (bf, midi);
                for (int c = 0; c < r.numChannels; ++c)
                    out.copyFrom (c, pos, bf, c, 0, n);
            }
            pos += n;
        }
        outs.push_back (std::move (out));
    }
    ms = Time::getMillisecondCounterHiRes() - t0;
    return outs;
}

bool writeWav (const File& f, const AudioBuffer<float>& b, double rate)
{
    f.deleteFile();
    std::unique_ptr<OutputStream> os = std::make_unique<FileOutputStream> (f);
    WavAudioFormat wav;
    auto writer = wav.createWriterFor (os, AudioFormatWriterOptions{}.withSampleRate (rate)
                                                                     .withNumChannels (b.getNumChannels())
                                                                     .withBitsPerSample (32)
                                                                     .withSampleFormat (AudioFormatWriterOptions::SampleFormat::floatingPoint));
    return writer != nullptr && writer->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
}

int64 countDifferent (const std::vector<AudioBuffer<float>>& a, const std::vector<AudioBuffer<float>>& b)
{
    if (a.size() != b.size())
        return -1;
    int64 diff = 0;
    for (size_t k = 0; k < a.size(); ++k)
    {
        if (a[k].getNumChannels() != b[k].getNumChannels() || a[k].getNumSamples() != b[k].getNumSamples())
            return -1;
        for (int c = 0; c < a[k].getNumChannels(); ++c)
        {
            const float* x = a[k].getReadPointer (c);
            const float* y = b[k].getReadPointer (c);
            for (int i = 0; i < a[k].getNumSamples(); ++i)
                if (std::memcmp (x + i, y + i, sizeof (float)) != 0)     // bit-identical, not just equal
                    ++diff;
        }
    }
    return diff;
}

String headTails (Document& d)
{
    String s;
    for (auto& r : d.regions)
    {
        ARA::ARATimeDuration head = -1.0, tail = -1.0;
        d.dc->getDocumentController().getPlaybackRegionHeadAndTailTime (r->region->getPluginRef(), &head, &tail);
        s << r->spec.id << ":" << String (head, 3) << "/" << String (tail, 3) << ",";
    }
    return s.dropLastCharacters (1);
}

/** The analyses each record stores: "ID:items:bytes,..." (core/Archive analysis bundle; "ID:bad" if it does not
    parse), and their total in 'total'. */
String decodeAnalyses (const MemoryBlock& mb, int64& total)
{
    total = 0;
    const auto res = nazori::readArchive (static_cast<const uint8_t*> (mb.getData()), mb.getSize());
    if (! res.ok)
        return "unreadable";
    String s;
    for (const auto& e : res.entries)
    {
        const auto id = String (e.modificationId).fromFirstOccurrenceOf ("mod:", false, false);
        std::vector<nazori::AnalysisItem> items;
        if (! nazori::readAnalysisBundle (e.state.analysisBlob.data(), e.state.analysisBlob.size(), items))
        {
            s << id << ":bad,";
            continue;
        }
        s << id << ":" << (int) items.size() << ":" << (int64) e.state.analysisBlob.size() << ",";
        total += (int64) e.state.analysisBlob.size();
    }
    return s.dropLastCharacters (1);
}

/** The note editor's part of each record: "ID:status:notes:areas:bytes,..." (status ok / newer / corrupt / none, the
    edits blob decoded with core/edit) and "ID:items,..." for the take references bundles. */
String decodeEdits (const MemoryBlock& mb, String& refs)
{
    refs.clear();
    const auto res = nazori::readArchive (static_cast<const uint8_t*> (mb.getData()), mb.getSize());
    if (! res.ok)
        return "unreadable";
    String s;
    for (const auto& e : res.entries)
    {
        const auto id = String (e.modificationId).fromFirstOccurrenceOf ("mod:", false, false);
        const auto& b = e.state.editsBlob;
        if (b.empty())
            s << id << ":none:0:0:0,";
        else
        {
            nazori::edit::StoredEdits st;
            const auto status = nazori::edit::decodeBlob (b.data(), b.size(), st);
            s << id << ":" << (status == nazori::edit::BlobStatus::ok ? "ok" : status == nazori::edit::BlobStatus::newerFormat
                                                                               ? "newer" : "corrupt")
              << ":" << (int) st.edits.notes.size() << ":" << (int) st.edits.protectedAreas.size() << ":" << (int) b.size() << ",";
        }
        std::vector<nazori::TakeRefsItem> items;
        refs << id << ":" << (nazori::readTakeRefsBundle (e.state.refsBlob.data(), e.state.refsBlob.size(), items)
                                  ? String ((int) items.size()) : String ("bad")) << ",";
    }
    refs = refs.dropLastCharacters (1);
    return s.dropLastCharacters (1);
}

/** (P2) Per record "ID:format:p1:type:key:tuning:epoch": the edits blob's format (0 = none), what a P1 reader (format 1,
    the P1 property bits) makes of it (ok / newer / corrupt / none), and the track's key / scale (the NZSC field). */
String decodeP2 (const MemoryBlock& mb)
{
    const auto res = nazori::readArchive (static_cast<const uint8_t*> (mb.getData()), mb.getSize());
    if (! res.ok)
        return "unreadable";
    String s;
    for (const auto& e : res.entries)
    {
        const auto id = String (e.modificationId).fromFirstOccurrenceOf ("mod:", false, false);
        const auto& b = e.state.editsBlob;
        uint32_t format = 0;
        String p1 ("none");
        if (b.size() >= 8)
        {
            format = (uint32_t) b[4] | ((uint32_t) b[5] << 8) | ((uint32_t) b[6] << 16) | ((uint32_t) b[7] << 24);
            nazori::edit::StoredEdits st;
            const auto status = nazori::edit::decodeBlob (b.data(), b.size(), st, nullptr, 1, nazori::edit::NoteProp::kP1All);
            p1 = status == nazori::edit::BlobStatus::ok ? "ok" : status == nazori::edit::BlobStatus::newerFormat ? "newer" : "corrupt";
        }
        nazori::NoteGridScale sc;
        const bool scaleOk = nazori::readNoteGridScale (e.state.scaleBlob.data(), e.state.scaleBlob.size(), sc);
        s << id << ":" << (int) format << ":" << p1 << ":" << (scaleOk ? String ((int) sc.type) : String ("bad")) << ":"
          << (int) sc.key << ":" << String (sc.tuningCents, 3) << ":" << (int64) sc.epoch << ",";
    }
    return s.dropLastCharacters (1);
}

String notifiedText (const Document& d)
{
    const auto& up = *d.updates;
    return "regions=" + String (up.regionChanged) + ",modifications=" + String (up.modificationChanged)
           + ",modification_data=" + String (up.modificationDataChanged);
}

String decodeRoles (const MemoryBlock& mb, String& params)
{
    const auto res = nazori::readArchive (static_cast<const uint8_t*> (mb.getData()), mb.getSize());
    if (! res.ok)
        return "unreadable(" + String (res.error) + ")";
    String s;
    for (const auto& e : res.entries)
    {
        s << String (e.modificationId).fromFirstOccurrenceOf ("mod:", false, false) << ":" << roleName (e.state.role) << ",";
        if (params.isEmpty())
            for (auto id : nazori::kAllParamIds)
                params << nazori::paramName (id) << "=" << String (nazori::getParam (e.state.params, id), 3) << ";";
    }
    return s.dropLastCharacters (1);
}

std::vector<std::array<double, 2>> gCycles;      // edit cycles made while a pass plays (message thread)

/** The screen's room for a new window, as the plug-in sees it before it is on one: a window that is larger opens smaller. */
String workArea()
{
    const auto& displays = Desktop::getInstance().getDisplays();
    const auto* d = displays.getDisplayForPoint (Desktop::getMousePosition().toFloat());
    if (d == nullptr)
        d = displays.getPrimaryDisplay();
    const auto area = d != nullptr ? d->userBounds.toNearestInt() : Rectangle<int>();
    return String (area.getWidth()) + "x" + String (area.getHeight());
}

void openEditorBriefly (AudioPluginInstance& inst, Document* d, String& result)
{
    if (auto* ed = inst.createEditorAndMakeActive())
    {
        // off the screen and without taking the keyboard focus from the person at the computer
        auto* win = new Component();
        win->addAndMakeVisible (ed);
        win->setSize (ed->getWidth(), ed->getHeight());
        win->setTopLeftPosition (-6000, -6000);
        win->addToDesktop (ComponentPeer::windowIgnoresKeyPresses | ComponentPeer::windowIsTemporary);
        win->setVisible (true);
        auto pumpFor = [d] (double ms)
        {
            const double end = Time::getMillisecondCounterHiRes() + ms;
            while (Time::getMillisecondCounterHiRes() < end)
            {
                MessageManager::getInstance()->runDispatchLoopUntil (10);
                if (d != nullptr)
                    d->dc->getDocumentController().notifyModelUpdates();
            }
        };
        pumpFor (800.0);
        result = String (ed->getWidth()) + "x" + String (ed->getHeight());
        delete ed;
        delete win;
        MessageManager::getInstance()->runDispatchLoopUntil (50);
    }
    else
        result = "none";
}

//==============================================================================
// scripted runs ('do' lines)

using TestCommandFn = int (*) (const void*, const char*, char*, int);

/** Calls the plug-in's NazoriTest_Command (the editor's calls) for this document. */
String pluginCommand (Document& d, DynamicLibrary& lib, const String& pluginPath, const String& text)
{
    auto fn = (TestCommandFn) lib.getFunction ("NazoriTest_Command");
    if (fn == nullptr)
    {
       #if JUCE_MAC
        const auto inner = File (pluginPath).getChildFile ("Contents/MacOS/Nazori");
       #else
        const auto inner = File (pluginPath).getChildFile ("Contents").getChildFile ("x86_64-win").getChildFile ("Nazori.vst3");
       #endif
        if (lib.open (inner.getFullPathName()))
            fn = (TestCommandFn) lib.getFunction ("NazoriTest_Command");
    }
    if (fn == nullptr)
        return "error: no NazoriTest_Command";
    std::vector<char> reply (65536, 0);
    const int r = fn ((const void*) d.dc->getDocumentController().getRef(), text.toRawUTF8(), reply.data(), (int) reply.size());
    return r == 0 ? String::fromUTF8 (reply.data()) : "error: code " + String (r);
}

int trackIndex (const Document& d, const String& name)
{
    for (size_t i = 0; i < d.seqs.size(); ++i)
        if (String (d.seqs[i].name) == name)
            return (int) i;
    return -1;
}

Document::Region* findRegion (Document& d, const String& id)
{
    for (auto& r : d.regions)
        if (r->spec.id == id)
            return r.get();
    return nullptr;
}

bool runScript (AudioPluginFormatManager& pfm, const PluginDescription& desc, Spec& spec, std::unique_ptr<Document>& docPtr,
                std::vector<std::unique_ptr<SourceData>>& data, DynamicLibrary& lib, const String& pluginPath,
                std::mt19937& rng, String& error)
{
    auto writeAll = [&] (const std::vector<AudioBuffer<float>>& outs, const String& name, double rate)
    {
        for (size_t k = 0; k < outs.size() && k < docPtr->regions.size(); ++k)
            writeWav (spec.out.getChildFile (docPtr->regions[k]->spec.id + "_" + name + ".wav"), outs[k], rate);
    };
    double lastCommandMs = Time::getMillisecondCounterHiRes();     // 'do wait-done' measures from the last command
    const double scriptStart = lastCommandMs;
    std::unique_ptr<ARAEditGuard> oneCycle;                         // 'do begin-edit' (the guards of the lines below nest in it)
    for (const auto& a : spec.actions)
    {
        Document& doc = *docPtr;        // (a reload replaces it)
        const String k = a[0];
        if (k == "reload")
        {
            // as a host saving, closing and reopening the song: store the archive, close the document, build the same
            // graph again (optionally with other audio for some sources: the same persistent IDs, other content, as
            // a file edited outside the song) and restore the archive in the creation edit cycle
            bool ok = false;
            const auto archive = storeArchive (doc, ok);
            int64 analysisBytes = 0;
            const auto analyses = decodeAnalyses (archive, analysisBytes);
            say ("RELOAD " + a[1] + " stored=" + String (ok ? 1 : 0) + " bytes=" + String ((int64) archive.getSize())
                 + " analysis_bytes=" + String (analysisBytes) + " analyses=" + analyses + " notified_before="
                 + notifiedText (doc));
            if (a.contains ("placed"))
                for (auto& s : spec.regions)
                    if (const auto* r = findRegion (doc, s.id))
                    {
                        s.songStart = r->spec.songStart;
                        s.modStart = r->spec.modStart;
                        s.duration = r->spec.duration;
                        s.track = r->spec.track;
                    }
            if (a.contains ("placed"))
            {
                for (size_t i = 0; i < spec.regions.size();)
                {
                    if (findRegion (doc, spec.regions[i].id) == nullptr)
                    {
                        spec.regions.erase (spec.regions.begin() + (long long) i);      // deleted in the song
                        data.erase (data.begin() + (long long) i);
                    }
                    else
                        ++i;
                }
            }
            docPtr.reset();             // 'doc' is gone from here on
            AudioFormatManager afm;
            afm.registerBasicFormats();
            bool reverse = false;
            for (int i = 2; i < a.size(); ++i)
            {
                if (a[i] == "reverse" || a[i] == "placed")
                {
                    reverse = reverse || a[i] == "reverse";     // the playback regions are created in the reverse order this time
                    continue;
                }
                const auto id = a[i].upToFirstOccurrenceOf ("=", false, false);
                const File f (a[i].fromFirstOccurrenceOf ("=", false, false));
                std::unique_ptr<AudioFormatReader> reader (afm.createReaderFor (f));
                bool found = false;
                for (size_t j = 0; j < spec.regions.size() && reader != nullptr; ++j)
                    if (spec.regions[j].id == id && data[j] != nullptr)
                    {
                        auto& s = *data[j];
                        s.rate = reader->sampleRate;
                        s.audio.setSize ((int) reader->numChannels, (int) reader->lengthInSamples);
                        reader->read (&s.audio, 0, (int) reader->lengthInSamples, 0, true, true);
                        found = true;
                    }
                if (! found) { error = "reload: cannot use " + a[i]; return false; }
                say ("INFO reload: " + id + " now plays " + f.getFileName());
            }
            bool restoreOk = false;
            docPtr = buildDocument (pfm, desc, spec, data, &archive, restoreOk, error, reverse);
            if (docPtr == nullptr)
                return false;
            say ("INFO reloaded " + a[1] + " restore_ok=" + String (restoreOk ? 1 : 0) + (reverse ? " regions_reversed=1" : ""));
            continue;
        }
        if (k == "notified")
        {
            say ("NOTIFIED " + a[1] + " " + notifiedText (doc));
            continue;
        }
        if (k == "render" || k == "render-rate" || k == "render-range")
        {
            Spec s2 = spec;
            const String mode = a[2];
            Range64 range;
            const Range64* fixed = nullptr;
            if (k == "render-rate")
                s2.rate = a[3].getDoubleValue();
            if (k == "render-range")
            {
                range = { (int64) std::floor (a[3].getDoubleValue() * s2.rate + 0.5), (int64) std::floor (a[4].getDoubleValue() * s2.rate + 0.5) };
                fixed = &range;
            }
            double ms = 0.0;
            const auto outs = renderPass (doc, s2, mode == "rt", mode == "double", rng, ms, fixed);
            writeAll (outs, a[1], s2.rate);
            say ("INFO render " + a[1] + " " + mode + " rate=" + String (s2.rate, 0) + " ms=" + String (ms, 1));
        }
        else if (k == "parallel-bounce")
        {
            // as a host does that renders its tracks at the same time: one thread for each event, and the message loop goes on
            const double tStart = Time::getMillisecondCounterHiRes();
            std::vector<AudioBuffer<float>> outs (doc.regions.size());
            std::vector<std::thread> threads;
            std::atomic<int> left { (int) doc.regions.size() };
            for (auto& rp : doc.regions)
            {
                if (rp->prepared)
                    rp->inst->releaseResources();
                rp->inst->setProcessingPrecision (AudioProcessor::singlePrecision);
                rp->inst->setNonRealtime (true);
                rp->inst->prepareToPlay (spec.rate, spec.block);
                rp->prepared = true;
                rp->precision = AudioProcessor::singlePrecision;
                rp->preparedRate = spec.rate;
                rp->playHead.rate = spec.rate;
            }
            for (size_t i = 0; i < doc.regions.size(); ++i)
                threads.emplace_back ([&, i]
                {
                    auto& r = *doc.regions[i];
                    const auto range = renderRange (r, spec);
                    const int len = (int) (range.end - range.start);
                    AudioBuffer<float> out (r.numChannels, len), block;
                    MidiBuffer midi;
                    for (int pos = 0; pos < len;)
                    {
                        const int n = jmin (len - pos, spec.block);
                        r.playHead.pos = range.start + pos;
                        block.setSize (r.numChannels, n, false, false, true);
                        block.clear();
                        r.inst->processBlock (block, midi);
                        for (int c = 0; c < r.numChannels; ++c)
                            out.copyFrom (c, pos, block, c, 0, n);
                        pos += n;
                    }
                    outs[i] = std::move (out);
                    left.fetch_sub (1);
                });
            while (left.load() > 0)
                MessageManager::getInstance()->runDispatchLoopUntil (5);
            for (auto& t : threads)
                t.join();
            writeAll (outs, a[1], spec.rate);
            say ("INFO parallel-bounce " + a[1] + " ms=" + String (Time::getMillisecondCounterHiRes() - tStart, 1));
        }
        else if (k == "edit-during-bounce")
        {
            for (auto& rp : doc.regions)
            {
                if (rp->prepared)
                    rp->inst->releaseResources();
                rp->inst->setProcessingPrecision (AudioProcessor::singlePrecision);
                rp->inst->setNonRealtime (true);
                rp->inst->prepareToPlay (spec.rate, spec.block);
                rp->prepared = true;
                rp->precision = AudioProcessor::singlePrecision;
                rp->preparedRate = spec.rate;
            }
            double bounceMs = 0.0;
            std::vector<AudioBuffer<float>> outs;
            std::mt19937 rng2 (7);
            const double tStart = Time::getMillisecondCounterHiRes();
            std::thread th ([&] { outs = renderPass (doc, spec, false, false, rng2, bounceMs); });
            Thread::sleep (a[2].getIntValue());
            const double t0 = Time::getMillisecondCounterHiRes();
            {
                const ARAEditGuard guard (doc.dc->getDocumentController());
            }
            const double t1 = Time::getMillisecondCounterHiRes();
            th.join();
            writeAll (outs, a[1], spec.rate);
            say ("EDITBOUNCE " + a[1] + " begin_editing_ms=" + String (t1 - t0, 1) + " edit_at_ms=" + String (t0 - tStart, 1)
                 + " bounce_ms=" + String (bounceMs, 1));
        }
        else if (k == "settle")
        {
            // quiet for 0.4 s, and the plug-in (its state command, if it has one) has no job left and no track at work: on a slow
            // machine the first report of an analysis can take longer than that. A track that only waits is given three seconds
            const double t0 = Time::getMillisecondCounterHiRes();
            auto since = [&] { return Time::getMillisecondCounterHiRes() - t0; };
            for (bool again = true; again && since() < 60000.0;)
            {
                again = false;
                settle (doc, 400, 120000);
                while (since() < 60000.0)
                {
                    const auto st = pluginCommand (doc, lib, pluginPath, "state");
                    const bool working = st.contains (":analysing:") || st.contains (":aligning:") || st.contains (":rendering:") || st.contains (":reading:")
                                         || (st.contains (" outstanding=") && ! st.contains (" outstanding=0 "));
                    if (! working && ! (st.contains (":waiting:") && since() < 3000.0))
                        break;
                    again = true;
                    pump (doc, 20);
                }
            }
            say ("INFO settled ms=" + String (since(), 1));
        }
        else if (k == "pump")
            pump (doc, a[1].getIntValue());
        else if (k == "command")
        {
            const String text = a.joinIntoString (" ", 1);
            lastCommandMs = Time::getMillisecondCounterHiRes();
            say ("CMD " + text + " => " + pluginCommand (doc, lib, pluginPath, text));
        }
        else if (k == "wait-read")
        {
            // until the plug-in has read the recordings of every track, whatever it has done with them so far
            const double t0 = Time::getMillisecondCounterHiRes();
            while (Time::getMillisecondCounterHiRes() - t0 < 60000.0)
            {
                const auto st = pluginCommand (doc, lib, pluginPath, "state");
                const bool begun = st.contains (":analysing:") || st.contains (":aligning:") || st.contains (":rendering:") || st.contains (":done:");
                if (begun && ! st.contains (":reading:") && ! st.contains (":waiting:"))
                    break;
                MessageManager::getInstance()->runDispatchLoopUntil (1);
            }
            say ("INFO read ms=" + String (Time::getMillisecondCounterHiRes() - t0, 1));
        }
        else if (k == "wait-done")
        {
            // until the plug-in has no job left and no target track is still at work (its state command), polled every
            // 2 ms with the message loop running: the time from the last 'do command' to the corrected audio being
            // published (a knob change: plan + render + publication)
            const double timeout = a.size() > 2 ? a[2].getDoubleValue() : 120000.0;
            const double t0 = Time::getMillisecondCounterHiRes();
            String st;
            bool done = false;
            while (Time::getMillisecondCounterHiRes() - t0 < timeout)
            {
                st = pluginCommand (doc, lib, pluginPath, "state");
                const bool busy = st.contains (":analysing:") || st.contains (":aligning:") || st.contains (":rendering:")
                                  || st.contains (":reading:") || st.contains (":waiting:");
                if (st.contains (" outstanding=0 ") && ! busy)
                {
                    done = true;
                    break;
                }
                MessageManager::getInstance()->runDispatchLoopUntil (2);
            }
            const double now = Time::getMillisecondCounterHiRes();
            say ("DONE " + a[1] + " ok=" + String (done ? 1 : 0) + " since_command_ms=" + String (now - lastCommandMs, 1)
                 + " waited_ms=" + String (now - t0, 1) + " " + st);
        }
        else if (k == "render-swap")
        {
            // render-swap NAME ID TRACK N AT_SECONDS COMMAND...: region ID alone in real time, in fixed blocks; at the
            // first block that starts at or after AT_SECONDS (song time) the plug-in command runs and the host waits
            // (message loop running) until the event's audio for the new edits is published (edit-state TRACK N), then
            // the same pass goes on: the swap crossfade (DESIGN_edit.md 9.1 step 6) lies right after that block start.
            // Prints "SWAP NAME at_sample=S waited_ms=..." (S = song sample at the playback rate)
            auto* rp = findRegion (doc, a[2]);
            if (rp == nullptr || a.size() < 7) { error = "render-swap: unknown region or too few values"; return false; }
            auto& r = *rp;
            if (r.prepared)
                r.inst->releaseResources();
            r.inst->setProcessingPrecision (AudioProcessor::singlePrecision);
            r.inst->setNonRealtime (false);
            r.inst->prepareToPlay (spec.rate, spec.block);
            r.prepared = true;
            r.precision = AudioProcessor::singlePrecision;
            r.preparedRate = spec.rate;
            r.playHead.rate = spec.rate;
            const auto range = renderRange (r, spec);
            const auto at = (int64) std::floor (a[5].getDoubleValue() * spec.rate + 0.5);
            const String cmd = a.joinIntoString (" ", 6);
            const int len = (int) (range.end - range.start);
            AudioBuffer<float> out (r.numChannels, len), bf;
            MidiBuffer midi;
            bool swapped = false;
            int64 swapAt = -1;
            double waited = 0.0;
            for (int pos = 0; pos < len;)
            {
                if (! swapped && range.start + pos >= at)
                {
                    swapped = true;
                    swapAt = range.start + pos;
                    lastCommandMs = Time::getMillisecondCounterHiRes();
                    say ("CMD " + cmd + " => " + pluginCommand (doc, lib, pluginPath, cmd));
                    const double t0 = Time::getMillisecondCounterHiRes();
                    while (Time::getMillisecondCounterHiRes() - t0 < 20000.0)
                    {
                        const auto st = pluginCommand (doc, lib, pluginPath, "edit-state " + a[3] + " " + a[4]);
                        if (st.contains (" current=1 ") && st.contains (" edit_waiting=0"))
                            break;
                        MessageManager::getInstance()->runDispatchLoopUntil (1);
                    }
                    waited = Time::getMillisecondCounterHiRes() - t0;
                }
                const int n = jmin (len - pos, spec.block);
                r.playHead.pos = range.start + pos;
                bf.setSize (r.numChannels, n, false, false, true);
                for (int c = 0; c < r.numChannels; ++c)
                    FloatVectorOperations::fill (bf.getWritePointer (c), 0.25f, n);
                r.inst->processBlock (bf, midi);
                for (int c = 0; c < r.numChannels; ++c)
                    out.copyFrom (c, pos, bf, c, 0, n);
                pos += n;
            }
            writeWav (spec.out.getChildFile (r.spec.id + "_" + a[1] + ".wav"), out, spec.rate);
            say ("SWAP " + a[1] + " at_sample=" + String (swapAt) + " start=" + String (range.start) + " waited_ms="
                 + String (waited, 1));
        }
        else if (k == "wait-edit" || k == "wait-consolidated")
        {
            // the note editor: until the event's audio for its current edits is published (wait-edit: a region patch or
            // a full render; wait-consolidated: the full correction), polled every 2 ms with the message loop running.
            // Prints "EDITDONE LABEL ok=... waited_ms=... <the test command edit-state>": its edit_to_patch_ms is the
            // plug-in's own time from the edit to the publication (DESIGN_edit.md 10.2)
            const String cmd = "edit-state " + a[2] + " " + (a.size() > 3 ? a[3] : String ("0"));
            const double timeout = a.size() > 4 ? a[4].getDoubleValue() : 120000.0;
            const double t0 = Time::getMillisecondCounterHiRes();
            String st;
            bool done = false;
            while (Time::getMillisecondCounterHiRes() - t0 < timeout)
            {
                st = pluginCommand (doc, lib, pluginPath, cmd);
                if (st.contains (" current=1 ") && st.contains (" edit_waiting=0")
                    && (k == "wait-edit" || st.contains (" consolidated=1 ")))
                {
                    done = true;
                    break;
                }
                MessageManager::getInstance()->runDispatchLoopUntil (2);
                doc.dc->getDocumentController().notifyModelUpdates();
            }
            say ("EDITDONE " + a[1] + " ok=" + String (done ? 1 : 0) + " waited_ms="
                 + String (Time::getMillisecondCounterHiRes() - t0, 1) + " " + st);
        }
        else if (k == "state")
            say ("STATE " + a[1] + " " + pluginCommand (doc, lib, pluginPath, "state"));
        else if (k == "editor-cycle")
        {
            // the plug-in's editor window opened for a moment and closed again (its poll and its destructor run)
            String size ("-");
            openEditorBriefly (*doc.editorInstance, &doc, size);
            say ("EDITOR " + a[1] + " size=" + size);
        }
        else if (k == "headtail")
            say ("HEADTAIL " + a[1] + " " + headTails (doc));
        else if (k == "reads")
        {
            String r;
            std::set<SourceData*> seen;
            for (auto& rp : doc.regions)
                if (seen.insert (rp->source).second)
                    r << rp->source->id << ":" << String (rp->source->reads.load()) << ",";
            say ("READS " + a[1] + " " + r.dropLastCharacters (1));
        }
        else if (k == "store")
        {
            bool ok = false;
            const auto mb = storeArchive (doc, ok);
            String params;
            const auto roles = decodeRoles (mb, params);
            int64 analysisBytes = 0;
            const auto analyses = decodeAnalyses (mb, analysisBytes);
            String refs;
            const auto edits = decodeEdits (mb, refs);
            say ("STORE " + a[1] + " ok=" + String (ok ? 1 : 0) + " roles=" + roles + " params=" + params.dropLastCharacters (1)
                 + " bytes=" + String ((int64) mb.getSize()) + " analysis_bytes=" + String (analysisBytes)
                 + " analyses=" + analyses + " hash=" + String::toHexString ((int64) nazori::fnv1a32 (mb.getData(), mb.getSize()))
                 + " edits=" + edits + " refs=" + refs + " p2=" + decodeP2 (mb));
            if (a.size() > 2 && mb.getSize() > 0)
                File (a[2]).replaceWithData (mb.getData(), mb.getSize());      // do store LABEL FILE: the bytes too
        }
        else if (k == "add-shared")
        {
            auto* of = findRegion (doc, a[2]);
            const int ti = trackIndex (doc, a[3]);
            if (of == nullptr || ti < 0) { error = "add-shared: unknown region or track"; return false; }
            auto r = std::make_unique<Document::Region>();
            r->spec = of->spec;
            r->spec.id = a[1];
            r->spec.track = ti;
            r->spec.songStart = a[4].getDoubleValue();
            r->source = of->source;
            r->sourceIndex = of->sourceIndex;
            r->numChannels = of->numChannels;
            r->modRef = of->modRef;
            r->props = of->props;
            r->props.startInPlaybackTime = r->spec.songStart;
            r->props.regionSequenceRef = doc.seqs[(size_t) ti].seq->getPluginRef();
            {
                const ARAEditGuard guard (doc.dc->getDocumentController());
                r->region = std::make_unique<ARAHostModel::PlaybackRegion> (
                    ARAHostModel::ConversionFunctions<Document::Region*, ARA::ARAPlaybackRegionHostRef>::toHostRef (r.get()),
                    doc.dc->getDocumentController(), *r->modRef, r->props);
            }
            if (! bindRenderer (doc, *r, pfm, desc, spec, error))
                return false;
            doc.regions.push_back (std::move (r));
            say ("INFO added " + a[1] + " sharing the modification of " + a[2] + " on " + a[3]);
        }
        else if (k == "move")
        {
            auto* r = findRegion (doc, a[1]);
            const int ti = trackIndex (doc, a[2]);
            if (r == nullptr || ti < 0) { error = "move: unknown region or track"; return false; }
            r->props.regionSequenceRef = doc.seqs[(size_t) ti].seq->getPluginRef();
            r->spec.track = ti;
            const ARAEditGuard guard (doc.dc->getDocumentController());
            r->region->update (r->props);
            say ("INFO moved " + a[1] + " to " + a[2]);
        }
        else if (k == "move-together")
        {
            const int ti = trackIndex (doc, a[1]);
            if (ti < 0) { error = "move-together: unknown track"; return false; }
            const ARAEditGuard guard (doc.dc->getDocumentController());
            for (int i = 2; i < a.size(); ++i)
            {
                auto* r = findRegion (doc, a[i]);
                if (r == nullptr) { error = "move-together: unknown region " + a[i]; return false; }
                r->props.regionSequenceRef = doc.seqs[(size_t) ti].seq->getPluginRef();
                r->spec.track = ti;
                r->region->update (r->props);
            }
            say ("INFO moved " + String (a.size() - 2) + " events to " + a[1]);
        }
        else if (k == "begin-edit")
            oneCycle = std::make_unique<ARAEditGuard> (doc.dc->getDocumentController());
        else if (k == "end-edit")
            oneCycle.reset();
        else if (k == "paste-archive")
        {
            MemoryBlock f;
            if (a.size() < 4 || ! File (a[1]).loadFileAsData (f)) { error = "paste-archive: cannot read " + a[1]; return false; }
            const auto res = nazori::readArchive (static_cast<const uint8_t*> (f.getData()), f.getSize());
            std::vector<nazori::ArchiveEntry> entries;
            for (int i = 3; i < a.size(); ++i)
                for (auto e : res.entries)
                    if (e.modificationId == ("mod:" + a[i].upToFirstOccurrenceOf ("=", false, false)).toStdString())
                    {
                        e.modificationId = ("mod:" + a[i].fromFirstOccurrenceOf ("=", false, false)).toStdString();
                        if (a[2].getLargeIntValue() != 0)
                            e.state.documentId = (uint64_t) a[2].getLargeIntValue();
                        entries.push_back (std::move (e));
                    }
            const auto bytes = nazori::writeArchive (entries);
            const MemoryBlock mb (bytes.data(), bytes.size());
            bool ok = false;
            {
                const ARAEditGuard guard (doc.dc->getDocumentController());
                ok = restoreBytes (doc, mb);
            }
            say ("INFO pasted " + String ((int) entries.size()) + " ok=" + String (ok ? 1 : 0));
        }
        else if (k == "restore-param")
        {
            // a partial restore into the existing document (a paste from a song with other settings)
            Spec s2 = spec;
            s2.params[a[1]] = a[2].getDoubleValue();
            const auto bytes = buildArchive (s2, spec.roles);
            MemoryBlock mb (bytes.data(), bytes.size());
            bool ok = false;
            {
                const ARAEditGuard guard (doc.dc->getDocumentController());
                ok = restoreBytes (doc, mb);
            }
            say ("INFO restored " + a[1] + "=" + a[2] + " ok=" + String (ok ? 1 : 0));
        }
        else if (k == "deactivate")
        {
            auto* r = findRegion (doc, a[1]);
            if (r == nullptr) { error = "deactivate: unknown region"; return false; }
            const bool on = a[2].getIntValue() != 0;
            auto& dc = doc.dc->getDocumentController();
            const ARAEditGuard guard (dc);
            if (on)
            {
                dc.deactivateAudioModificationForUndoHistory (r->modRef->getPluginRef(), true);
                dc.deactivateAudioSourceForUndoHistory (doc.sources[r->sourceIndex]->getPluginRef(), true);
            }
            else
            {
                dc.deactivateAudioSourceForUndoHistory (doc.sources[r->sourceIndex]->getPluginRef(), false);
                dc.deactivateAudioModificationForUndoHistory (r->modRef->getPluginRef(), false);
            }
            say ("INFO " + a[1] + (on ? " deactivated" : " reactivated"));
        }
        else if (k == "time")
            say ("TIME " + a[1] + " ms=" + String (Time::getMillisecondCounterHiRes() - scriptStart, 1));
        else if (k == "mem")
            say ("MEM " + a[1] + " private_mb=" + String ((double) privateBytes() / 1048576.0, 1));
        else if (k == "place")
        {
            // place ID SONGSTART MODSTART DURATION [PLAYDURATION]: the event trimmed / moved in one edit cycle
            auto* r = findRegion (doc, a[1]);
            if (r == nullptr || a.size() < 5) { error = "place: unknown region or too few values"; return false; }
            r->props.startInPlaybackTime = a[2].getDoubleValue();
            r->props.startInModificationTime = a[3].getDoubleValue();
            r->props.durationInModificationTime = a[4].getDoubleValue();
            r->props.durationInPlaybackTime = a.size() > 5 ? a[5].getDoubleValue() : a[4].getDoubleValue();
            r->spec.songStart = r->props.startInPlaybackTime;
            r->spec.modStart = r->props.startInModificationTime;
            r->spec.duration = r->props.durationInPlaybackTime;
            const double t0 = Time::getMillisecondCounterHiRes();
            { const ARAEditGuard guard (doc.dc->getDocumentController()); r->region->update (r->props); }
            lastCommandMs = t0;
            say ("INFO placed " + a[1] + " edit_ms=" + String (Time::getMillisecondCounterHiRes() - t0, 2));
        }
        else if (k == "shift")
        {
            // shift DELTA ID...: several events moved by DELTA seconds in one edit cycle
            const double t0 = Time::getMillisecondCounterHiRes();
            {
                const ARAEditGuard guard (doc.dc->getDocumentController());
                for (int i = 2; i < a.size(); ++i)
                {
                    auto* r = findRegion (doc, a[i]);
                    if (r == nullptr) { error = "shift: unknown region " + a[i]; return false; }
                    r->props.startInPlaybackTime += a[1].getDoubleValue();
                    r->spec.songStart = r->props.startInPlaybackTime;
                    r->region->update (r->props);
                }
            }
            lastCommandMs = t0;
            gCycles.push_back ({ t0, Time::getMillisecondCounterHiRes() });
            say ("INFO shifted by " + a[1] + " edit_ms=" + String (Time::getMillisecondCounterHiRes() - t0, 2));
        }
        else if (k == "cycle")
        {
            // cycle [N] [GAP_MS] [meet]: N edit cycles with nothing in them (an edit of something else in the song). A cycle takes
            // 0.01 ms and a block comes every ms or so: they meet by chance only, and never where both follow the same tick of the
            // machine. With 'meet' each cycle begins about when a block does (0.05 ms before it is due: play-start).
            const int n = a.size() > 1 ? a[1].getIntValue() : 1;
            const bool meet = a.size() > 3 && a[3] == "meet";
            double mx = 0.0, sum = 0.0;
            for (int i = 0; i < n; ++i)
            {
                if (meet && doc.player != nullptr)
                    for (const double from = Time::getMillisecondCounterHiRes(), early = 0.05 + 0.002 * (i % 11 - 5);;)
                    {
                        const double now = Time::getMillisecondCounterHiRes(), left = doc.player->due.load() - early - now;
                        if ((left <= 0.0 && left > -0.01) || now > from + 5.0)
                            break;
                    }
                const double t0 = Time::getMillisecondCounterHiRes();
                { const ARAEditGuard guard (doc.dc->getDocumentController()); }
                const double t = Time::getMillisecondCounterHiRes() - t0;
                gCycles.push_back ({ t0, t0 + t });
                mx = jmax (mx, t);
                sum += t;
                if (a.size() > 2)
                    pump (doc, a[2].getIntValue());
            }
            say ("CYCLE n=" + String (n) + " max_ms=" + String (mx, 3) + " mean_ms=" + String (sum / n, 3));
        }
        else if (k == "access")
        {
            // access ID 0|1: the host disables / enables the source's sample access (as during a render or a file move)
            auto* r = findRegion (doc, a[1]);
            if (r == nullptr) { error = "access: unknown region"; return false; }
            const double t0 = Time::getMillisecondCounterHiRes();
            doc.sources[r->sourceIndex]->enableAudioSourceSamplesAccess (a[2].getIntValue() != 0);
            say ("INFO access " + a[1] + " " + a[2] + " ms=" + String (Time::getMillisecondCounterHiRes() - t0, 2));
        }
        else if (k == "remove")
        {
            // remove ID [destroy]: the event deleted (its instance goes first or, 'late', after the graph edit); its
            // modification and source stay for the undo history unless 'destroy'
            size_t i = 0;
            while (i < doc.regions.size() && doc.regions[i]->spec.id != a[1]) ++i;
            if (i == doc.regions.size()) { error = "remove: unknown region"; return false; }
            std::unique_ptr<Document::Region> r;
            {
                const std::lock_guard<std::mutex> l (doc.playMutex);
                r = std::move (doc.regions[i]);
                doc.regions.erase (doc.regions.begin() + (long long) i);
            }
            if (r->prepared)
                r->inst->releaseResources();
            const bool destroy = a.contains ("destroy"), late = a.contains ("late"), history = a.contains ("history");
            if (! late) { r->dropRenderer(); r->inst.reset(); }
            {
                const ARAEditGuard guard (doc.dc->getDocumentController());
                r->region.reset();
                if (history)
                {
                    auto& dc = doc.dc->getDocumentController();
                    dc.deactivateAudioModificationForUndoHistory (r->modRef->getPluginRef(), true);
                    dc.deactivateAudioSourceForUndoHistory (doc.sources[r->sourceIndex]->getPluginRef(), true);
                }
                if (destroy)
                {
                    r->mod.reset();
                    doc.sources[r->sourceIndex].reset();
                }
            }
            if (late) { r->dropRenderer(); r->inst.reset(); }
            if (! destroy)
                doc.graveyard.push_back (std::move (r));
            say ("INFO removed " + a[1] + (destroy ? " (destroyed)" : ""));
        }
        else if (k == "undelete")
        {
            size_t i = 0;
            while (i < doc.graveyard.size() && doc.graveyard[i]->spec.id != a[1]) ++i;
            const int ti = a.size() > 2 ? trackIndex (doc, a[2]) : i < doc.graveyard.size() ? doc.graveyard[i]->spec.track : -1;
            if (i == doc.graveyard.size() || ti < 0) { error = "undelete: unknown region or track"; return false; }
            auto r = std::move (doc.graveyard[i]);
            doc.graveyard.erase (doc.graveyard.begin() + (long long) i);
            r->spec.track = ti;
            r->props.regionSequenceRef = doc.seqs[(size_t) ti].seq->getPluginRef();
            {
                auto& dc = doc.dc->getDocumentController();
                const ARAEditGuard guard (dc);
                dc.deactivateAudioSourceForUndoHistory (doc.sources[r->sourceIndex]->getPluginRef(), false);
                dc.deactivateAudioModificationForUndoHistory (r->modRef->getPluginRef(), false);
                r->region = std::make_unique<ARAHostModel::PlaybackRegion> (
                    ARAHostModel::ConversionFunctions<Document::Region*, ARA::ARAPlaybackRegionHostRef>::toHostRef (r.get()),
                    dc, *r->modRef, r->props);
            }
            if (! bindRenderer (doc, *r, pfm, desc, spec, error))
                return false;
            r->prepared = false;
            doc.regions.push_back (std::move (r));
            say ("INFO undeleted " + a[1]);
        }
        else if (k == "duplicate-track")
        {
            const int from = trackIndex (doc, a[1]), to = trackIndex (doc, a[2]);
            if (from < 0 || to < 0) { error = "duplicate-track: unknown track"; return false; }
            auto& dc = doc.dc->getDocumentController();
            const ARAEditGuard guard (dc);
            for (auto& r : doc.regions)
                if (r->spec.track == from)
                {
                    auto c = std::make_unique<Document::Clone>();
                    c->modId = "mod:" + r->spec.id.toStdString() + "'";
                    auto mp = ARAHostModel::AudioModification::getEmptyProperties();
                    mp.persistentID = c->modId.c_str();
                    c->mod = dc.cloneAudioModification (r->modRef->getPluginRef(),
                                                        ARAHostModel::ConversionFunctions<Document::Clone*, ARA::ARAAudioModificationHostRef>::toHostRef (c.get()), &mp);
                    auto pp = r->props;
                    pp.regionSequenceRef = doc.seqs[(size_t) to].seq->getPluginRef();
                    c->region = dc.createPlaybackRegion (c->mod, ARAHostModel::ConversionFunctions<Document::Clone*, ARA::ARAPlaybackRegionHostRef>::toHostRef (c.get()), &pp);
                    doc.clones.push_back (std::move (c));
                }
            say ("INFO duplicated " + a[1] + " as " + a[2]);
        }
        else if (k == "remove-track")
        {
            const int ti = trackIndex (doc, a[1]);
            if (ti < 0) { error = "remove-track: unknown track"; return false; }
            const ARAEditGuard guard (doc.dc->getDocumentController());
            doc.seqs[(size_t) ti].seq.reset();          // (its place in the list stays, so the others keep theirs)
            doc.seqs[(size_t) ti].name.clear();
            say ("INFO removed track " + a[1]);
        }
        else if (k == "add-track")
        {
            TrackSpec ts;
            ts.name = a[1];
            ts.order = a[2].getIntValue();
            spec.tracks.push_back (ts);
            doc.seqs.push_back ({ ts.name.toStdString(), nullptr });
            auto& s = doc.seqs.back();
            auto p = ARAHostModel::RegionSequence::getEmptyProperties();
            p.name = s.name.c_str();
            p.orderIndex = ts.order;
            p.musicalContextRef = doc.context->getPluginRef();
            const ARAEditGuard guard (doc.dc->getDocumentController());
            s.seq = std::make_unique<ARAHostModel::RegionSequence> (
                ARAHostModel::ConversionFunctions<size_t, ARA::ARARegionSequenceHostRef>::toHostRef (doc.seqs.size()),
                doc.dc->getDocumentController(), p);
            say ("INFO added track " + a[1]);
        }
        else if (k == "add")
        {
            // add ID FILE TRACK SONGSTART MODSTART DURATION: Nazori put on one more event while the song is open
            const int ti = trackIndex (doc, a[3]);
            if (ti < 0 || a.size() < 7) { error = "add: unknown track or too few values"; return false; }
            AudioFormatManager afm;
            afm.registerBasicFormats();
            std::unique_ptr<AudioFormatReader> reader (afm.createReaderFor (File (a[2])));
            if (reader == nullptr) { error = "add: cannot read " + a[2]; return false; }
            auto s = std::make_unique<SourceData>();
            s->id = a[1];
            s->persistentId = ("src:" + a[1]).toStdString();
            s->name = File (a[2]).getFileName().toStdString();
            s->rate = reader->sampleRate;
            s->audio.setSize ((int) reader->numChannels, (int) reader->lengthInSamples);
            reader->read (&s->audio, 0, (int) reader->lengthInSamples, 0, true, true);
            auto* src = s.get();
            data.push_back (std::move (s));
            RegionSpec rs;
            rs.id = a[1];
            rs.file = File (a[2]);
            rs.track = ti;
            rs.songStart = a[4].getDoubleValue();
            rs.modStart = a[5].getDoubleValue();
            rs.duration = a[6].getDoubleValue();
            spec.regions.push_back (rs);
            auto r = std::make_unique<Document::Region>();
            r->spec = rs;
            r->source = src;
            r->numChannels = src->audio.getNumChannels();
            r->modId = ("mod:" + rs.id).toStdString();
            {
                auto& dc = doc.dc->getDocumentController();
                const ARAEditGuard guard (dc);
                auto sp = ARAHostModel::AudioSource::getEmptyProperties();
                sp.name = src->name.c_str();
                sp.persistentID = src->persistentId.c_str();
                sp.sampleCount = src->length();
                sp.sampleRate = src->rate;
                sp.channelCount = src->audio.getNumChannels();
                sp.merits64BitSamples = false;
                doc.sources.push_back (std::make_unique<ARAHostModel::AudioSource> (AudioAccess::SourceConv::toHostRef (src), dc, sp));
                doc.sources.back()->enableAudioSourceSamplesAccess (true);
                r->sourceIndex = doc.sources.size() - 1;
                auto mp = ARAHostModel::AudioModification::getEmptyProperties();
                mp.persistentID = r->modId.c_str();
                r->mod = std::make_unique<ARAHostModel::AudioModification> (
                    ARAHostModel::ConversionFunctions<Document::Region*, ARA::ARAAudioModificationHostRef>::toHostRef (r.get()),
                    dc, *doc.sources.back(), mp);
                r->modRef = r->mod.get();
                auto pp = ARAHostModel::PlaybackRegion::getEmptyProperties();
                pp.transformationFlags = ARA::kARAPlaybackTransformationNoChanges;
                pp.startInModificationTime = rs.modStart;
                pp.durationInModificationTime = rs.duration;
                pp.startInPlaybackTime = rs.songStart;
                pp.durationInPlaybackTime = rs.duration;
                pp.musicalContextRef = doc.context->getPluginRef();
                pp.regionSequenceRef = doc.seqs[(size_t) ti].seq->getPluginRef();
                r->props = pp;
                r->region = std::make_unique<ARAHostModel::PlaybackRegion> (
                    ARAHostModel::ConversionFunctions<Document::Region*, ARA::ARAPlaybackRegionHostRef>::toHostRef (r.get()),
                    dc, *r->modRef, r->props);
            }
            if (! bindRenderer (doc, *r, pfm, desc, spec, error))
                return false;
            if (doc.player != nullptr)
            {
                r->inst->setNonRealtime (false);
                r->inst->prepareToPlay (spec.rate, doc.player->block);
                r->prepared = true;
                r->preparedRate = spec.rate;
            }
            lastCommandMs = Time::getMillisecondCounterHiRes();
            {
                const std::lock_guard<std::mutex> l (doc.playMutex);
                if (doc.player != nullptr)
                {
                    AudioBuffer<float> b (r->numChannels, (int) (doc.player->to - doc.player->from));
                    b.clear();
                    doc.player->outs[r->spec.id] = std::move (b);
                }
                doc.regions.push_back (std::move (r));
            }
            say ("INFO added " + a[1] + " on " + a[3]);
        }
        else if (k == "play-start")
        {
            // play-start NAME FROM TO [BLOCK] [SPEED]: a thread plays every event block by block in real time (x SPEED);
            // the following 'do' lines run on this (the message) thread meanwhile
            doc.stopPlayer();
            auto p = std::make_unique<Document::Player>();
            p->name = a[1];
            p->rate = spec.rate;
            p->block = a.size() > 4 ? a[4].getIntValue() : spec.block;
            p->speed = a.size() > 5 ? a[5].getDoubleValue() : 1.0;
            p->from = (int64) std::floor (a[2].getDoubleValue() * spec.rate + 0.5);
            p->to = (int64) std::floor (a[3].getDoubleValue() * spec.rate + 0.5);
            p->pos.store (p->from);
            for (auto& rp : doc.regions)
            {
                if (rp->prepared)
                    rp->inst->releaseResources();
                rp->inst->setProcessingPrecision (AudioProcessor::singlePrecision);
                rp->inst->setNonRealtime (false);
                rp->inst->prepareToPlay (spec.rate, p->block);
                rp->prepared = true;
                rp->precision = AudioProcessor::singlePrecision;
                rp->preparedRate = spec.rate;
                rp->playHead.rate = spec.rate;
                const double a0 = rp->props.startInPlaybackTime - 1.0, a1 = a0 + rp->props.durationInPlaybackTime + 2.0;
                if (doc.regions.size() > 60 && (a1 * spec.rate < (double) p->from || a0 * spec.rate > (double) p->to))
                    continue;                   // outside the range: played, not recorded
                AudioBuffer<float> b (rp->numChannels, (int) (p->to - p->from));
                b.clear();
                p->outs[rp->spec.id] = std::move (b);
            }
            auto* pl = p.get();
            pl->times.reserve ((size_t) ((p->to - p->from) / p->block + 8));
            pl->cycles.reserve (pl->times.capacity());
            gCycles.clear();
            auto* dp = &doc;
            if (std::getenv ("NAZORI_HOST_BESIDE") != nullptr)
            {
                pl->pieces.reserve (pl->times.capacity() + 64);
                p->beside = std::thread ([pl]
                {
                    // (256 floats: nothing but arithmetic, no memory, no locks, no calls into the system)
                    float a[256];
                    for (int i = 0; i < 256; ++i) a[i] = (float) i * 0.001f;
                    auto work = [&a] (int rounds)
                    {
                        for (int r = 0; r < rounds; ++r)
                            for (int i = 0; i < 256; ++i)
                                a[i] = 0.999f * a[i] + 0.001f * a[(i + 7) & 255];
                    };
                    int rounds = 64;
                    double best = 1.0e9, perMs = 0.0;
                    for (int k = 0; k < 40; ++k)            // about 1.5 ms, by the quickest of the tries of a size
                    {
                        const double s0 = Time::getMillisecondCounterHiRes();
                        const int64 c0 = threadCycles();
                        work (rounds);
                        const double s = Time::getMillisecondCounterHiRes() - s0;
                        perMs = jmax (perMs, (double) (threadCycles() - c0) / jmax (1.0e-3, s));
                        if (s < 0.7 && k < 20) { rounds *= 2; best = 1.0e9; continue; }
                        best = jmin (best, s);
                    }
                    rounds = jmax (1, (int) (1.5 * rounds / best));
                    const double blockMs = 1000.0 * pl->block / pl->rate / pl->speed;
                    double due = Time::getMillisecondCounterHiRes();
                    while (! pl->besideStop.load() && pl->pieces.size() < pl->pieces.capacity())
                    {
                        const int64 c0 = threadCycles();
                        work (rounds);
                        pl->pieces.push_back ((double) (threadCycles() - c0) / jmax (1.0, perMs));
                        due = jmax (due + blockMs, Time::getMillisecondCounterHiRes() - blockMs);
                        while (Time::getMillisecondCounterHiRes() < due && ! pl->besideStop.load())
                            Thread::sleep (1);
                    }
                    if (a[0] == 12345.0f) std::cout << " ";  // (the work must not be optimised away)
                });
            }
            p->th = std::thread ([pl, dp]
            {
                AudioBuffer<float> bf;
                MidiBuffer midi;
                for (int k = 0; k < 8; ++k)         // cycles per ms: of 8 busy half milliseconds the one interrupted least
                {
                    const double s0 = Time::getMillisecondCounterHiRes();
                    const int64 c0 = threadCycles();
                    double s = s0;
                    while (s < s0 + 0.5)
                        s = Time::getMillisecondCounterHiRes();
                    pl->cyclesPerMs = jmax (pl->cyclesPerMs, (double) (threadCycles() - c0) / (s - s0));
                }
                const double t0 = Time::getMillisecondCounterHiRes();
                const double blockMs = 1000.0 * pl->block / pl->rate;
                for (int64 pos = pl->from; pos < pl->to && ! pl->stop.load(); pos += pl->block)
                {
                    const double due = t0 + 1000.0 * (double) (pos - pl->from) / pl->rate / pl->speed;
                    pl->due.store (due);
                    double now = Time::getMillisecondCounterHiRes();
                    while (now < due - 0.05)
                    {
                        Thread::sleep (due - now > 2.0 ? 1 : 0);
                        now = Time::getMillisecondCounterHiRes();
                    }
                    if (now > due + blockMs) ++pl->late;
                    pl->pos.store (pos);
                    const int n = (int) jmin ((int64) pl->block, pl->to - pos);
                    const std::lock_guard<std::mutex> l (dp->playMutex);
                    const double b0 = Time::getMillisecondCounterHiRes();
                    const int64 c0 = threadCycles();
                    for (auto& rp : dp->regions)
                    {
                        if (! rp->prepared)
                            continue;
                        rp->playHead.pos = pos;
                        bf.setSize (rp->numChannels, n, false, false, true);
                        for (int c = 0; c < rp->numChannels; ++c)
                            FloatVectorOperations::fill (bf.getWritePointer (c), 0.25f, n);
                        rp->inst->processBlock (bf, midi);
                        const auto it = pl->outs.find (rp->spec.id);
                        if (it == pl->outs.end())
                            continue;
                        auto& out = it->second;
                        for (int c = 0; c < rp->numChannels; ++c)
                            out.copyFrom (c, (int) (pos - pl->from), bf, c, 0, n);
                    }
                    const double ms = Time::getMillisecondCounterHiRes() - b0;
                    pl->cycles.push_back (threadCycles() - c0);
                    pl->times.push_back ({ (double) (pos - pl->from), b0, b0 + ms });
                    pl->maxMs = jmax (pl->maxMs, ms);
                    pl->sumMs += ms;
                    ++pl->blocks;
                }
            });
            doc.player = std::move (p);
            say ("INFO playing " + a[1]);
        }
        else if (k == "where")
            say ("WHERE " + a[1] + " song=" + String (doc.player != nullptr ? (double) doc.player->pos.load() / doc.player->rate : -1.0, 4)
                 + " ms=" + String (Time::getMillisecondCounterHiRes() - scriptStart, 1));
        else if (k == "play-wait" || k == "play-stop")
        {
            // play-wait: until the range is played (the message loop runs); play-stop: now. Writes <ID>_<NAME>.wav (the range)
            if (doc.player == nullptr) { error = "no player"; return false; }
            if (k == "play-wait")
                while (doc.player->pos.load() + doc.player->block < doc.player->to)
                    pump (doc, 20);
            else
                doc.player->stop.store (true);
            doc.player->th.join();
            doc.player->besideStop.store (true);
            if (doc.player->beside.joinable())
                doc.player->beside.join();
            for (const auto& [id, b] : doc.player->outs)
                writeWav (spec.out.getChildFile (id + "_" + doc.player->name + ".wav"), b, doc.player->rate);
            {
                FileOutputStream f (spec.out.getChildFile ("times_" + doc.player->name + ".csv"));
                for (const auto& x : doc.player->times) f << "B," << (int64) x[0] << "," << String (x[1], 4) << "," << String (x[2], 4) << "\n";
                for (size_t i = 0; i < doc.player->cycles.size(); ++i)
                    f << "U," << (int64) doc.player->times[i][0] << ","
                      << String ((double) doc.player->cycles[i] / jmax (1.0, doc.player->cyclesPerMs), 4) << "\n";
                for (const auto& x : gCycles) f << "C,0," << String (x[0], 4) << "," << String (x[1], 4) << "\n";
                for (size_t i = 0; i < doc.player->pieces.size(); ++i) f << "N," << (int64) i << "," << String (doc.player->pieces[i], 4) << "\n";
            }
            say ("PLAY " + doc.player->name + " blocks=" + String (doc.player->blocks) + " late=" + String (doc.player->late)
                 + " max_block_ms=" + String (doc.player->maxMs, 3) + " mean_block_ms="
                 + String (doc.player->sumMs / jmax<int64> (1, doc.player->blocks), 4) + " from=" + String (doc.player->from));
            doc.player.reset();
        }
        else if (k == "first-sound")
        {
            // first-sound LABEL TIMEOUT_MS: polls every event with one real-time block at its loudest place; prints when
            // each one first gives sound (ms since the last 'command' / edit / the start of the script)
            const double timeout = a[2].getDoubleValue();
            struct P { Document::Region* r; int64 pos; double ms; };
            std::vector<P> ps;
            for (auto& rp : doc.regions)
            {
                auto& r = *rp;
                const auto& au = r.source->audio;
                const auto m0 = (int64) (r.props.startInModificationTime * r.source->rate);
                const auto m1 = jmin ((int64) au.getNumSamples(), m0 + (int64) (r.props.durationInModificationTime * r.source->rate));
                float best = -1.0f;
                int64 at = m0;
                for (int64 i = m0; i < m1; ++i)
                    if (std::abs (au.getSample (0, (int) i)) > best) { best = std::abs (au.getSample (0, (int) i)); at = i; }
                const double song = r.props.startInPlaybackTime + ((double) at / r.source->rate - r.props.startInModificationTime);
                if (r.prepared) r.inst->releaseResources();
                r.inst->setProcessingPrecision (AudioProcessor::singlePrecision);
                r.inst->setNonRealtime (false);
                r.inst->prepareToPlay (spec.rate, spec.block);
                r.prepared = true;
                r.precision = AudioProcessor::singlePrecision;
                r.preparedRate = spec.rate;
                r.playHead.rate = spec.rate;
                ps.push_back ({ &r, (int64) (song * spec.rate) - spec.block / 2, -1.0 });
            }
            AudioBuffer<float> bf;
            MidiBuffer midi;
            const double t0 = Time::getMillisecondCounterHiRes();
            size_t left = ps.size();
            while (left > 0 && Time::getMillisecondCounterHiRes() - t0 < timeout)
            {
                for (auto& p : ps)
                {
                    if (p.ms >= 0.0)
                        continue;
                    p.r->playHead.pos = p.pos;
                    bf.setSize (p.r->numChannels, spec.block, false, false, true);
                    for (int c = 0; c < p.r->numChannels; ++c)
                        FloatVectorOperations::fill (bf.getWritePointer (c), 0.25f, spec.block);
                    p.r->inst->processBlock (bf, midi);
                    if (bf.getMagnitude (0, spec.block) > 0.0f)
                    {
                        p.ms = Time::getMillisecondCounterHiRes() - lastCommandMs;
                        --left;
                    }
                }
                pump (doc, 10);
            }
            String t;
            for (auto& p : ps)
                t << p.r->spec.id << ":" << roundToInt (p.ms) << ",";
            say ("SOUND " + a[1] + " silent=" + String ((int) left) + " " + t.dropLastCharacters (1));
        }
        else if (k == "open-editor")
        {
            // open-editor NAME [ID]: the editor of the document's editor instance (no ID) or of ID's own instance, shown
            // off-screen without taking the focus; close-editor NAME
            auto* own = a.size() > 2 ? findRegion (doc, a[2]) : nullptr;
            if (a.size() > 2 && own == nullptr) { error = "open-editor: unknown region"; return false; }
            auto* inst = own != nullptr ? own->inst.get() : doc.editorInstance.get();
           #if JUCE_WINDOWS
            [[maybe_unused]] static auto* watch = SetWindowsHookExW (4 /* WH_CALLWNDPROC */, &watchKeyboard, nullptr, GetCurrentThreadId());
           #endif
            std::unique_ptr<AudioProcessorEditor> ed (inst->createEditorAndMakeActive());
            if (ed == nullptr) { error = "open-editor: none"; return false; }
            ed->setTopLeftPosition (-6000, -6000);
            ed->addToDesktop (ComponentPeer::windowIgnoresKeyPresses | ComponentPeer::windowIsTemporary);
            ed->setVisible (true);
            say ("INFO editor " + a[1] + " open " + String (ed->getWidth()) + "x" + String (ed->getHeight()));
            doc.editors[a[1]] = std::move (ed);
        }
        else if (k == "panel")
        {
            const auto it = doc.editors.find (a[1]);
            if (it == doc.editors.end()) { error = "panel: no such window"; return false; }
            doc.panels.erase (a[1]);
            if (a.size() > 3)
                doc.panels[a[1]] = std::make_unique<Document::Panel> (*it->second, a[2].getIntValue(), a[3].getIntValue());
        }
        else if (k == "drop-keyboard")
        {
            // what a window of another program does that comes up (Windows only)
           #if JUCE_WINDOWS
            SetFocus (nullptr);
           #endif
        }
        else if (k == "close-editor")
        {
            doc.closeEditor (a[1]);
            MessageManager::getInstance()->runDispatchLoopUntil (20);
            say ("INFO editor " + a[1] + " closed");
        }
        else if (k == "select-in-host")
        {
            // select-in-host EDITORID|- ID: the host tells the editor view of that instance ('-': the document's editor
            // instance) that event ID is selected, as a click on the event does
            auto* sel = findRegion (doc, a[2]);
            const auto* own = a[1] != "-" ? findRegion (doc, a[1]) : nullptr;
            if (sel == nullptr || (own == nullptr && a[1] != "-")) { error = "select-in-host: unknown region"; return false; }
            const auto& ext = own != nullptr ? own->extension : doc.editorExtension;
            const auto* raw = *reinterpret_cast<const ARA::ARAPlugInExtensionInstance* const*> (&ext);
            ARA::Host::EditorView view (raw);
            auto ref = sel->region->getPluginRef();
            const ARA::SizedStruct<ARA_STRUCT_MEMBER (ARAViewSelection, timeRange)> vs { 1u, &ref, 0u, nullptr, nullptr };
            view.notifySelection (&vs);
            say ("INFO selected " + a[2] + " in " + a[1]);
        }
        else if (k == "click-event")
        {
            auto* sel = a[2] == "-" ? nullptr : findRegion (doc, a[2]);
            if (sel == nullptr && a[2] != "-") { error = "click-event: unknown region"; return false; }
            auto tellAll = [&]
            {
                for (auto& r : doc.regions)
                    if (r->inst != nullptr)
                    {
                        const auto* raw = *reinterpret_cast<const ARA::ARAPlugInExtensionInstance* const*> (&r->extension);
                        ARA::Host::EditorView view (raw);
                        auto ref = sel != nullptr ? sel->region->getPluginRef() : ARA::ARAPlaybackRegionRef {};
                        const ARA::SizedStruct<ARA_STRUCT_MEMBER (ARAViewSelection, timeRange)> vs { sel != nullptr ? 1u : 0u,
                                                                                                    sel != nullptr ? &ref : nullptr, 0u, nullptr, nullptr };
                        view.notifySelection (&vs);
                    }
            };
            tellAll();
            pump (doc, 15);
            doc.closeEditor (a[1]);
            if (sel != nullptr)
            {
                tellAll();
                pump (doc, 8);
                std::unique_ptr<AudioProcessorEditor> ed (sel->inst->createEditorAndMakeActive());
                if (ed == nullptr) { error = "click-event: no editor"; return false; }
                ed->setTopLeftPosition (-6000, -6000);
                ed->addToDesktop (ComponentPeer::windowIgnoresKeyPresses | ComponentPeer::windowIsTemporary);
                ed->setVisible (true);
                doc.editors[a[1]] = std::move (ed);
            }
            const auto shown = doc.editors.find (a[1]);
            say ("INFO clicked " + a[2] + " window " + a[1] + (shown != doc.editors.end() ? " " + String (shown->second->getWidth()) + "x" + String (shown->second->getHeight()) : String()));
        }
        else if (k == "cursor")
        {
            const double until = Time::getMillisecondCounterHiRes() + (a.size() > 2 ? a[2].getDoubleValue() : 100.0);
            AudioBuffer<float> bf;
            MidiBuffer midi;
            while (Time::getMillisecondCounterHiRes() < until)
            {
                for (auto& rp : doc.regions)
                    if (rp->inst != nullptr && rp->prepared && rp->precision == AudioProcessor::singlePrecision && ! rp->inst->isNonRealtime())
                    {
                        rp->playHead.pos = (int64) std::floor (a[1].getDoubleValue() * spec.rate + 0.5);
                        rp->playHead.playing = false;
                        bf.setSize (rp->numChannels, spec.block, false, false, true);
                        rp->inst->processBlock (bf, midi);
                        if (bf.getMagnitude (0, spec.block) > 0.0f) { error = "cursor: sound while stopped"; return false; }
                        rp->playHead.playing = true;
                    }
                pump (doc, 10);
            }
        }
        else if (k == "play-requests")
            say ("PLAYREQ " + a[1] + " n=" + String (Playback::requests) + " last=" + String (Playback::requested, 4) + " starts=" + String (Playback::starts)
                 + " stops=" + String (Playback::stops));
        else
        {
            error = "unknown action " + k;
            return false;
        }
    }
    return true;
}

//==============================================================================
int runPlain (AudioPluginFormatManager& pfm, const PluginDescription& desc, const StringArray& a)
{
    if (a.size() < 2) { say ("plain mode needs in.wav out.wav"); return 1; }
    int block = 512;
    bool random = false, dbl = false, editor = false;
    for (int i = 2; i < a.size(); ++i)
    {
        if (a[i] == "--block" && i + 1 < a.size()) block = a[++i].getIntValue();
        else if (a[i] == "--random") random = true;
        else if (a[i] == "--double") dbl = true;
        else if (a[i] == "--editor") editor = true;
    }
    AudioFormatManager afm;
    afm.registerBasicFormats();
    std::unique_ptr<AudioFormatReader> reader (afm.createReaderFor (File (a[0])));
    if (reader == nullptr) { say ("cannot read " + a[0]); return 2; }
    const int nCh = (int) reader->numChannels, len = (int) reader->lengthInSamples;
    const double sr = reader->sampleRate;
    AudioBuffer<float> in (nCh, len), out (nCh, len);
    reader->read (&in, 0, len, 0, true, true);

    String err;
    auto inst = pfm.createPluginInstance (desc, sr, block, err);
    if (inst == nullptr) { say ("CREATE FAILED: " + err); return 4; }
    AudioProcessor::BusesLayout layout;
    const auto set = nCh == 1 ? AudioChannelSet::mono() : AudioChannelSet::stereo();
    layout.inputBuses.add (set);
    layout.outputBuses.add (set);
    if (! inst->setBusesLayout (layout)) { say ("LAYOUT FAILED"); return 5; }
    if (dbl)
        inst->setProcessingPrecision (AudioProcessor::doublePrecision);
    inst->setNonRealtime (true);
    inst->prepareToPlay (sr, block);
    std::mt19937 rng (99);
    MidiBuffer midi;
    AudioBuffer<float> bf;
    AudioBuffer<double> bd;
    for (int pos = 0; pos < len;)
    {
        const int n = jmin (len - pos, random ? (int) (rng() % (uint32) block) + 1 : block);
        if (inst->isUsingDoublePrecision())
        {
            bd.setSize (nCh, n, false, false, true);
            for (int c = 0; c < nCh; ++c)
                for (int i = 0; i < n; ++i)
                    bd.setSample (c, i, (double) in.getSample (c, pos + i));
            inst->processBlock (bd, midi);
            for (int c = 0; c < nCh; ++c)
                for (int i = 0; i < n; ++i)
                    out.setSample (c, pos + i, (float) bd.getSample (c, i));
        }
        else
        {
            bf.setSize (nCh, n, false, false, true);
            for (int c = 0; c < nCh; ++c)
                bf.copyFrom (c, 0, in, c, pos, n);
            inst->processBlock (bf, midi);
            for (int c = 0; c < nCh; ++c)
                out.copyFrom (c, pos, bf, c, 0, n);
        }
        pos += n;
    }
    int64 diff = 0;
    for (int c = 0; c < nCh; ++c)
        for (int i = 0; i < len; ++i)
            if (std::memcmp (in.getReadPointer (c) + i, out.getReadPointer (c) + i, sizeof (float)) != 0)
                ++diff;
    writeWav (File (a[1]), out, sr);
    String editorSize = "-";
    if (editor)
        openEditorBriefly (*inst, nullptr, editorSize);
    say ("RESULT mode=plain latency=" + String (inst->getLatencySamples()) + " tail=" + String (inst->getTailLengthSeconds(), 3)
         + " double=" + String (inst->isUsingDoublePrecision() ? 1 : 0) + " channels=" + String (nCh) + " samples=" + String (len)
         + " different=" + String (diff) + " editor=" + editorSize + " work_area=" + workArea());
    inst->releaseResources();
    return diff == 0 ? 0 : 6;
}
} // namespace

//==============================================================================
int main (int argc, char* argv[])
{
    ScopedJuceInitialiser_GUI init;
    if (argc < 3)
    {
        say ("usage: NazoriAraHost Nazori.vst3 spec.txt  |  NazoriAraHost --plain Nazori.vst3 in.wav out.wav [--block N] [--random] [--double] [--editor]");
        return 1;
    }
    const bool plain = String (argv[1]) == "--plain";
    const String pluginPath (argv[plain ? 2 : 1]);

    AudioPluginFormatManager pfm;
    addDefaultFormatsToManager (pfm);
    OwnedArray<PluginDescription> types;
    for (auto* f : pfm.getFormats())
        if (f->fileMightContainThisPluginType (pluginPath))
            f->findAllTypesForFile (types, pluginPath);
    if (types.isEmpty()) { say ("SCAN FAILED"); return 3; }
    const auto& desc = *types[0];
    say ("INFO plugin " + desc.name + " | " + desc.manufacturerName + " | " + desc.version + " | ara=" + String (desc.hasARAExtension ? 1 : 0));

    if (plain)
    {
        StringArray a;
        for (int i = 3; i < argc; ++i)
            a.add (argv[i]);
        return runPlain (pfm, desc, a);
    }

    Spec spec;
    String error;
    if (! parseSpec (File (String (argv[2])), spec, error)) { say ("SPEC ERROR: " + error); return 2; }

    // keeps the VST3 module loaded from the first document to the last, as a DAW does (JUCE unloads a module when its
    // last instance goes; a document controller does not count, and a module unloaded and loaded again between two
    // documents is not what a host does)
    String keeperError;
    auto moduleKeeper = pfm.createPluginInstance (desc, spec.rate, spec.block, keeperError);
    spec.out.createDirectory();

    // the audio files, one source each
    AudioFormatManager afm;
    afm.registerBasicFormats();
    std::vector<std::unique_ptr<SourceData>> data;
    for (const auto& r : spec.regions)
    {
        if (r.shareOf.isNotEmpty())
        {
            data.push_back (nullptr);       // a split plays the source of the region it shares the modification with
            continue;
        }
        std::unique_ptr<AudioFormatReader> reader (afm.createReaderFor (r.file));
        if (reader == nullptr) { say ("cannot read " + r.file.getFullPathName()); return 2; }
        auto s = std::make_unique<SourceData>();
        s->id = r.id;
        s->persistentId = ("src:" + r.id).toStdString();
        s->name = r.file.getFileName().toStdString();
        s->rate = reader->sampleRate;
        s->audio.setSize ((int) reader->numChannels, (int) reader->lengthInSamples);
        reader->read (&s->audio, 0, (int) reader->lengthInSamples, 0, true, true);
        s->readFail = spec.readFail.count (r.id) > 0;
        if (spec.fakeLength.count (r.id) > 0)
            s->declaredLength = (int64) std::floor (spec.fakeLength[r.id] * s->rate + 0.5);
        data.push_back (std::move (s));
    }

    MemoryBlock initialArchive;
    const MemoryBlock* restore = nullptr;
    if (spec.restoreFile != File())
    {
        if (! spec.restoreFile.loadFileAsData (initialArchive)) { say ("cannot read " + spec.restoreFile.getFullPathName()); return 2; }
        restore = &initialArchive;
    }
    else if (! spec.roles.empty() || ! spec.params.empty() || ! spec.editsBlobs.empty() || ! spec.refsBlobs.empty())
    {
        const auto bytes = buildArchive (spec, spec.roles);
        initialArchive.replaceAll (bytes.data(), bytes.size());
        restore = &initialArchive;
    }

    bool restoreOk = true;
    auto doc = buildDocument (pfm, desc, spec, data, restore, restoreOk, error);
    if (doc == nullptr) { say ("BUILD FAILED: " + error); return 4; }
    say ("INFO built " + String ((int) doc->regions.size()) + " regions, restore_ok=" + String (restoreOk ? 1 : 0));

    std::mt19937 rng (spec.seed);
    if (! spec.actions.empty())
    {
        DynamicLibrary lib;
        String scriptError;
        const bool ok = runScript (pfm, desc, spec, doc, data, lib, pluginPath, rng, scriptError);
        if (doc == nullptr)
        {
            say ("SCRIPT ERROR: " + scriptError);
            say ("RESULT ok=0 mode=script");
            return 5;
        }
        const auto& up = *doc->updates;
        const String progress = "started=" + String (up.started) + ",updated=" + String (up.updated) + ",completed="
                                + String (up.completed) + ",violations=" + String (up.violations) + ",open=" + String (up.anyOpen() ? 1 : 0);
        const String notified = notifiedText (*doc);
        const int regions = (int) doc->regions.size();
        const double c0 = Time::getMillisecondCounterHiRes();
        doc.reset();
        say ("CLOSE ms=" + String (Time::getMillisecondCounterHiRes() - c0, 1));
        lib.close();
        moduleKeeper.reset();
        if (! ok)
            say ("SCRIPT ERROR: " + scriptError);
        say ("RESULT ok=" + String (ok ? 1 : 0) + " mode=script regions=" + String (regions) + " restore_ok=" + String (restoreOk ? 1 : 0)
             + " progress=" + progress + " notified=" + notified);
        return ok ? 0 : 5;
    }
    auto writeAll = [&] (const std::vector<AudioBuffer<float>>& outs, const String& pass)
    {
        bool ok = true;
        for (size_t k = 0; k < outs.size() && k < spec.regions.size(); ++k)
            ok = writeWav (spec.out.getChildFile (spec.regions[k].id + "_" + pass + ".wav"), outs[k], spec.rate) && ok;
        return ok;
    };

    double msEarly = 0.0, msOffline = 0.0, msRt = 0.0, msDouble = 0.0, msSettle = 0.0;
    if (spec.earlyRt)
        writeAll (renderPass (*doc, spec, true, false, rng, msEarly), "early");
    if (spec.settleFirst)
        msSettle += settle (*doc, 400, 120000);
    say ("INFO offline pass");
    const auto offline = renderPass (*doc, spec, false, false, rng, msOffline);
    writeAll (offline, "offline");
    msSettle += settle (*doc, 400, 120000);
    const String headTail1 = headTails (*doc);

    int64 rtDiff = -2, dblDiff = -2;
    if (spec.rt)
    {
        const auto rt = renderPass (*doc, spec, true, false, rng, msRt);
        writeAll (rt, "rt");
        rtDiff = countDifferent (offline, rt);
    }
    if (spec.dbl)
    {
        const auto d = renderPass (*doc, spec, false, true, rng, msDouble);
        writeAll (d, "double");
        dblDiff = countDifferent (offline, d);
    }

    say ("INFO store");
    bool storeOk = false;
    const auto archive = storeArchive (*doc, storeOk);
    String params;
    const String rolesStored = decodeRoles (archive, params);
    spec.out.getChildFile ("archive.bin").replaceWithData (archive.getData(), archive.getSize());
    int64 archiveAnalysisBytes = 0;
    const String archiveAnalyses = decodeAnalyses (archive, archiveAnalysisBytes);

    String editorSize = "-";
    if (spec.editor)
        openEditorBriefly (*doc->editorInstance, doc.get(), editorSize);

    // a role change through a partial restore (what the editor's buttons store), then the roles and head / tail again
    String headTail2 = "-", rolesAfterChange = "-";
    int64 changeDiff = -2;
    if (spec.changeRoleId.isNotEmpty())
    {
        std::map<String, nazori::Role> roles;
        int changeTrack = -1;
        for (const auto& r : spec.regions)
            if (r.id == spec.changeRoleId)
                changeTrack = r.track;
        for (const auto& r : spec.regions)
            roles[r.id] = r.track == changeTrack ? spec.changeRole
                          : spec.changeRole == nazori::Role::reference ? nazori::Role::target
                          : spec.roles.count (r.id) ? spec.roles[r.id] : nazori::Role::automatic;
        const auto bytes = buildArchive (spec, roles);
        MemoryBlock mb (bytes.data(), bytes.size());
        bool ok = false;
        {
            const ARAEditGuard guard (doc->dc->getDocumentController());
            ok = restoreBytes (*doc, mb);
        }
        msSettle += settle (*doc, 400, 120000);
        headTail2 = headTails (*doc) + (ok ? "" : "(restore failed)");
        double msChange = 0.0;
        const auto after = renderPass (*doc, spec, false, false, rng, msChange);
        writeAll (after, "afterchange");
        changeDiff = countDifferent (offline, after);
        bool ok2 = false;
        String p2;
        rolesAfterChange = decodeRoles (storeArchive (*doc, ok2), p2);
    }

    const auto& up = *doc->updates;
    const String progress = "started=" + String (up.started) + ",updated=" + String (up.updated) + ",completed="
                            + String (up.completed) + ",violations=" + String (up.violations) + ",open=" + String (up.anyOpen() ? 1 : 0);
    const String notified = notifiedText (*doc);
    const String readers = String (doc->audio->created) + "/" + String (doc->audio->destroyed);

    // archive round trip: the same graph in a fresh document, restored from what the first one stored
    int roundtripIdentical = -1, archiveIdentical = -1;
    String rolesRoundtrip = "-";
    say ("INFO closing the document");
    if (spec.roundtrip)
    {
        doc.reset();            // as a host closing the song
        say ("INFO closed; round trip");
        bool restoreOk2 = false;
        auto doc2 = buildDocument (pfm, desc, spec, data, &archive, restoreOk2, error);
        if (doc2 == nullptr) { say ("ROUNDTRIP BUILD FAILED: " + error); return 4; }
        say ("INFO round trip document built, restore_ok=" + String (restoreOk2 ? 1 : 0));
        double ms2 = 0.0;
        const auto again = renderPass (*doc2, spec, false, false, rng, ms2);
        say ("INFO round trip rendered");
        writeAll (again, "roundtrip");
        settle (*doc2, 300, 120000);
        say ("INFO round trip settled");
        bool ok2 = false;
        const auto archive2 = storeArchive (*doc2, ok2);
        String p2;
        rolesRoundtrip = decodeRoles (archive2, p2);
        roundtripIdentical = restoreOk2 && countDifferent (offline, again) == 0 ? 1 : 0;
        archiveIdentical = ok2 && archive2 == archive ? 1 : 0;
        doc2.reset();
    }
    else
        doc.reset();

    moduleKeeper.reset();
    say ("RESULT ok=1 regions=" + String ((int) spec.regions.size()) + " rate=" + String (spec.rate, 0)
         + " restore_ok=" + String (restoreOk ? 1 : 0)
         + " offline_ms=" + String (msOffline, 1) + " rt_ms=" + String (msRt, 1) + " double_ms=" + String (msDouble, 1)
         + " early_ms=" + String (msEarly, 1) + " settle_ms=" + String (msSettle, 1)
         + " rt_vs_offline_diff=" + String (rtDiff) + " double_vs_offline_diff=" + String (dblDiff)
         + " headtail=" + headTail1 + " headtail_after_change=" + headTail2
         + " roles_stored=" + rolesStored + " roles_after_change=" + rolesAfterChange + " roles_roundtrip=" + rolesRoundtrip
         + " params_stored=" + params.dropLastCharacters (1)
         + " store_ok=" + String (storeOk ? 1 : 0) + " archive_bytes=" + String ((int) archive.getSize())
         + " archive_analyses=" + archiveAnalyses + " archive_analysis_bytes=" + String (archiveAnalysisBytes)
         + " roundtrip_identical=" + String (roundtripIdentical) + " archive_identical=" + String (archiveIdentical)
         + " change_vs_offline_diff=" + String (changeDiff)
         + " progress=" + progress + " notified=" + notified + " readers_created/destroyed=" + readers
         + " editor=" + editorSize + " work_area=" + workArea());
    return 0;
}
