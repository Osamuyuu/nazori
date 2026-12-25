#include "SharedState.h"

#include <cstring>
#include <deque>
#include <new>
#include <set>

namespace nazori
{

//==============================================================================
float ChunkedAudio::at (int c, int64_t i) const noexcept
{
    if (i < 0 || i >= length || c < 0 || c >= numChannels())
        return 0.0f;
    const auto& chunk = chunks[(size_t) c][(size_t) (i / kChunkSamples)];
    return chunk != nullptr ? (*chunk)[(size_t) (i % kChunkSamples)] : 0.0f;
}

const float* ChunkedAudio::run (int c, int64_t i, int64_t n, int64_t& runLength) const noexcept
{
    runLength = 0;
    if (i < 0 || i >= length || n <= 0 || c < 0 || c >= numChannels())
        return nullptr;
    const int64_t k = i / kChunkSamples, off = i - k * kChunkSamples;
    const auto& chunk = chunks[(size_t) c][(size_t) k];
    if (chunk == nullptr)
        return nullptr;
    runLength = std::min ({ n, (int64_t) chunk->size() - off, length - i });
    return runLength > 0 ? chunk->data() + off : nullptr;
}

void ChunkedAudio::read (int c, int64_t i, int64_t n, float* out) const noexcept
{
    for (int64_t done = 0; done < n;)
    {
        const int64_t k = i + done;
        int64_t m = 0;
        if (const float* p = run (c, k, n - done, m); p != nullptr)
        {
            std::memcpy (out + done, p, sizeof (float) * (size_t) m);
            done += m;
            continue;
        }
        // outside the audio (or a missing chunk): silence up to where audio starts again
        m = k < 0 ? std::min (n - done, -k) : (k < length ? std::min (n - done, kChunkSamples - k % kChunkSamples) : n - done);
        std::memset (out + done, 0, sizeof (float) * (size_t) m);
        done += m;
    }
}

ChunkedAudio ChunkedAudio::fromChannels (const std::vector<std::vector<float>>& channels)
{
    ChunkedAudio a;
    a.length = channels.empty() ? 0 : (int64_t) channels.front().size();
    const int64_t nc = numChunksFor (a.length);
    a.chunks.resize (channels.size());
    for (size_t c = 0; c < channels.size(); ++c)
    {
        a.chunks[c].reserve ((size_t) nc);
        for (int64_t k = 0; k < nc; ++k)
        {
            const int64_t from = k * kChunkSamples, to = std::min (a.length, from + kChunkSamples);
            const auto& ch = channels[c];
            auto chunk = std::make_shared<Chunk> ((size_t) (to - from), 0.0f);
            const int64_t have = std::min<int64_t> (to, (int64_t) ch.size()) - from;
            if (have > 0)
                std::memcpy (chunk->data(), ch.data() + from, sizeof (float) * (size_t) have);
            a.chunks[c].push_back (std::move (chunk));
        }
    }
    return a;
}

size_t ChunkedAudio::bytes() const noexcept
{
    size_t n = 0;
    for (const auto& ch : chunks)
        for (const auto& k : ch)
            if (k != nullptr)
                n += k->size() * sizeof (float);
    return n;
}

//==============================================================================
namespace
{
    uint64_t nextModificationUid() noexcept
    {
        static std::atomic<uint64_t> n { 0 };
        return ++n;
    }
}

ModificationShared::ModificationShared() : uid (nextModificationUid()) {}

RenderRefs ModificationShared::findRefs (uint64_t key, uint64_t targetContentHash)
{
    const std::lock_guard<std::mutex> l (refsMutex);
    const auto it = refs.find (key);
    if (it == refs.end() || ! it->second.refs.fits (targetContentHash))
        return {};
    it->second.used = ++refsClock;
    return it->second.refs;
}

void ModificationShared::putRefs (uint64_t key, const RenderRefs& r)
{
    if (! r.valid || r.targetHash == 0)
        return;
    const std::lock_guard<std::mutex> l (refsMutex);
    const bool first = std::none_of (refs.begin(), refs.end(), [&r] (const auto& x)
    {
        return x.second.stored && x.second.refs.targetHash == r.targetHash;
    });
    auto& e = refs[key];
    e.refs = r;
    e.stored = e.stored || first;
    e.used = ++refsClock;
    dropOldRefs();
}

void ModificationShared::keepRefs (const std::vector<uint64_t>& keys)
{
    const std::lock_guard<std::mutex> l (refsMutex);
    bool changed = false;
    for (auto& [key, e] : refs)
    {
        const bool stored = std::find (keys.begin(), keys.end(), key) != keys.end();
        changed = changed || stored != e.stored;
        e.stored = stored;
    }
    refsKept = refsClock;
    dropOldRefs();
    if (changed)
        archiveChanged.store (true);
}

void ModificationShared::dropOldRefs()
{
    std::vector<std::pair<uint64_t, uint64_t>> old;     // (used, key), newest first
    std::map<uint64_t, size_t> inUse, earlier;          // target take -> entries (several events may play one take)
    size_t numInUse = 0, numEarlier = 0, all = 0;
    for (const auto& [key, e] : refs)
        if (e.stored)
        {
            ++inUse[e.refs.targetHash];
            ++numInUse;
        }
        else
            old.push_back ({ e.used, key });
    std::sort (old.rbegin(), old.rend());
    for (const auto& [used, key] : old)
    {
        const uint64_t take = refs.at (key).refs.targetHash;
        const bool tooOld = used <= refsKept && (++earlier[take] > kEarlierPerUse * std::max<size_t> (1, inUse[take])
                                                 || ++numEarlier > kEarlierRefs + kEarlierPerUse * numInUse);
        if (tooOld || ++all > kMostRefs)
            refs.erase (key);
    }
}

std::vector<std::pair<uint64_t, RenderRefs>> ModificationShared::allRefs() const
{
    // (in a fixed order, the map's: the same references give the same archive bytes)
    std::vector<std::pair<uint64_t, RenderRefs>> v;
    const std::lock_guard<std::mutex> l (refsMutex);
    for (const auto& [key, e] : refs)
        if (e.stored)
            v.push_back ({ key, e.refs });
    return v;
}

void ModificationShared::setAllRefs (const std::vector<std::pair<uint64_t, RenderRefs>>& v)
{
    const std::lock_guard<std::mutex> l (refsMutex);
    refs.clear();
    for (const auto& [key, r] : v)
        if (r.valid && r.targetHash != 0)
            refs[key] = { r, true, ++refsClock };
}

void ModificationShared::copyRefsFrom (const ModificationShared& o)
{
    setAllRefs (o.allRefs());
    followsEdits.store (o.followsEdits.load());
}

std::shared_ptr<const Plan> EditedPlans::find (uint64_t key)
{
    const std::lock_guard<std::mutex> l (mutex);
    for (auto it = plans.begin(); it != plans.end(); ++it)
        if (it->first == key)
        {
            plans.splice (plans.begin(), plans, it);
            return plans.front().second;
        }
    return nullptr;
}

void EditedPlans::put (uint64_t key, std::shared_ptr<const Plan> plan)
{
    const std::lock_guard<std::mutex> l (mutex);
    plans.remove_if ([key] (const auto& p) { return p.first == key; });
    plans.emplace_front (key, std::move (plan));
    size_t bytes = 0, kept = 0;
    for (auto it = plans.begin(); it != plans.end();)
    {
        bytes += it->second->outTime.capacity() * 3 * sizeof (double);
        it = ++kept > 1 && (kept > 32 || bytes > (size_t (64) << 20)) ? plans.erase (it) : std::next (it);
    }
}

ModificationShared::Effective ModificationShared::effective() const
{
    const std::lock_guard<std::mutex> l (effectiveMutex);
    Effective e = current;
    if (e.edits == nullptr)
        e.edits = std::make_shared<const ModificationEdits>();
    return e;
}

void ModificationShared::setEffective (std::shared_ptr<const ModificationEdits> e, uint32_t serial)
{
    const std::lock_guard<std::mutex> l (effectiveMutex);
    if (serial == 0)
        committedEdits = e;
    current.edits = std::move (e);
    current.previewSerial = serial;
}

std::shared_ptr<const ModificationEdits> ModificationShared::committed() const
{
    const std::lock_guard<std::mutex> l (effectiveMutex);
    return committedEdits != nullptr ? committedEdits : std::make_shared<const ModificationEdits>();
}

//==============================================================================
struct InteractiveLane::Impl
{
    struct Entry
    {
        std::shared_ptr<JobTicket> ticket;
        const void* owner = nullptr;
        const void* doc = nullptr;
    };

    std::mutex mutex;
    std::condition_variable cv;         // work arrived / quit
    std::condition_variable doneCv;     // a job finished
    std::deque<Entry> queue;
    Entry running;
    bool quit = false;
    std::thread thread;

    Impl()
    {
        thread = std::thread ([this]
        {
            juce::Thread::setCurrentThreadName ("Nazori interactive");
            for (;;)
            {
                Entry e;
                {
                    std::unique_lock<std::mutex> l (mutex);
                    cv.wait (l, [this] { return quit || ! queue.empty(); });
                    if (quit)
                        return;
                    e = std::move (queue.front());
                    queue.pop_front();
                    if (e.ticket == nullptr || ! e.ticket->tryClaim())
                        continue;               // cancelled (claimed and dropped) before it started
                    running = e;
                }
                e.ticket->run();
                {
                    const std::lock_guard<std::mutex> l (mutex);
                    running = Entry();
                }
                doneCv.notify_all();
            }
        });
    }

    ~Impl()
    {
        {
            const std::lock_guard<std::mutex> l (mutex);
            quit = true;
            for (auto& e : queue)
                if (e.ticket != nullptr)
                {
                    e.ticket->cancel();
                    if (e.ticket->tryClaim())
                        e.ticket->finishUnrun();
                }
            queue.clear();
            if (running.ticket != nullptr)
                running.ticket->cancel();
        }
        cv.notify_all();
        if (thread.joinable())
            thread.join();
    }
};

namespace
{
    std::shared_ptr<InteractiveLane::Impl> acquireLane()
    {
        static std::mutex m;
        static std::weak_ptr<InteractiveLane::Impl> weak;
        const std::lock_guard<std::mutex> l (m);
        auto p = weak.lock();
        if (p == nullptr)
        {
            p = std::make_shared<InteractiveLane::Impl>();
            weak = p;
        }
        return p;
    }
}

InteractiveLane::InteractiveLane() = default;

// (the owner cancels its own jobs first, cancelAllAndWait (doc); other documents' jobs keep their place, and the last
// user's release ends the thread: Impl's destructor)
InteractiveLane::~InteractiveLane() = default;

void InteractiveLane::submit (std::shared_ptr<JobTicket> t, const void* owner, const void* doc)
{
    if (t == nullptr)
        return;
    if (impl == nullptr)
        impl = acquireLane();       // the thread starts with the first job, not at plug-in scan time
    {
        const std::lock_guard<std::mutex> l (impl->mutex);
        // a newer job of the same owner makes the older one useless
        for (auto it = impl->queue.begin(); it != impl->queue.end();)
        {
            if (it->owner == owner && owner != nullptr)
            {
                it->ticket->cancel();
                if (it->ticket->tryClaim())
                    it->ticket->finishUnrun();
                it = impl->queue.erase (it);
            }
            else
                ++it;
        }
        if (impl->running.ticket != nullptr && impl->running.owner == owner && owner != nullptr)
            impl->running.ticket->cancel();
        impl->queue.push_back ({ std::move (t), owner, doc });
    }
    impl->cv.notify_all();
}

void InteractiveLane::cancelAllAndWait (const void* doc, int timeoutMs)
{
    if (impl == nullptr)
        return;
    std::unique_lock<std::mutex> l (impl->mutex);
    for (auto it = impl->queue.begin(); it != impl->queue.end();)
    {
        if (doc == nullptr || it->doc == doc)
        {
            it->ticket->cancel();
            if (it->ticket->tryClaim())
                it->ticket->finishUnrun();
            it = impl->queue.erase (it);
        }
        else
            ++it;
    }
    auto mine = [this, doc] { return impl->running.ticket != nullptr && (doc == nullptr || impl->running.doc == doc); };
    if (mine())
        impl->running.ticket->cancel();
    impl->doneCv.wait_for (l, std::chrono::milliseconds (timeoutMs), [&] { return ! mine(); });
}

int InteractiveLane::outstanding (const void* doc) const
{
    if (impl == nullptr)
        return 0;
    const std::lock_guard<std::mutex> l (impl->mutex);
    int n = impl->running.ticket != nullptr && impl->running.doc == doc ? 1 : 0;
    for (const auto& e : impl->queue)
        n += e.doc == doc && e.ticket != nullptr && e.ticket->getState() == JobTicket::queued ? 1 : 0;
    return n;
}

const EngineImpl& activeEngine() noexcept
{
#if NAZORI_TEST_HOOKS
    static const bool useStub = []
    {
        const auto e = juce::SystemStats::getEnvironmentVariable ("NAZORI_ENGINE", {});
        if (e.isNotEmpty())
            return e == "stub";
        for (const char* v : { "NAZORI_STUB_DELAY_MS", "NAZORI_STUB_NO_IDENTITY", "NAZORI_STUB_GAIN", "NAZORI_STUB_FAIL",
                               "NAZORI_STUB_COUNT", "NAZORI_STUB_STATE", "NAZORI_STUB_SHARE", "NAZORI_STUB_SHIFT_MS",
                               "NAZORI_STUB_COVERAGE" })
            if (juce::SystemStats::getEnvironmentVariable (v, {}).isNotEmpty())
                return true;
        return false;
    }();
    return useStub ? stubEngine() : realEngine();
#else
    return realEngine();
#endif
}

//==============================================================================
void RestoredAnalyses::add (const std::shared_ptr<const std::vector<AnalysisItem>>& items)
{
    if (items == nullptr)
        return;
    const std::lock_guard<std::mutex> l (mutex);
    for (size_t i = 0; i < items->size(); ++i)
        if ((*items)[i].takeHash != 0 && ! (*items)[i].blob.empty())
            index[(*items)[i].takeHash] = { items, i };
    count.store (index.size());
}

bool RestoredAnalyses::find (const Take& take, const RenderContext* context, Analysis& out) const
{
    out = Analysis();
    if (empty())
        return false;
    const uint64_t h = contentHash (take, context);     // the validation: the audio as it is now
    std::shared_ptr<const std::vector<AnalysisItem>> items;
    size_t i = 0;
    {
        const std::lock_guard<std::mutex> l (mutex);
        const auto it = index.find (h);
        if (h == 0 || it == index.end())
            return false;
        items = it->second.first;
        i = it->second.second;
    }
    const auto& blob = (*items)[i].blob;
    if (Analysis::deserialise (blob.data(), blob.size(), out) == Status::ok && out.contentHash() == h)
        return true;
    out = Analysis();
    return false;
}

size_t RestoredAnalyses::size() const
{
    const std::lock_guard<std::mutex> l (mutex);
    return index.size();
}

size_t RestoredAnalyses::bytes() const
{
    const std::lock_guard<std::mutex> l (mutex);
    size_t n = 0;
    for (const auto& [h, e] : index)
        n += (*e.first)[e.second].blob.size();
    return n;
}

//==============================================================================
Rcu::~Rcu()
{
    // no readers are left when the owner goes away
    const std::lock_guard<std::mutex> l (retiredMutex);
    retired.clear();
}

Rcu::ReadScope::ReadScope (Rcu& r) noexcept : rcu (r)
{
    for (;;)
    {
        const uint32_t e = rcu.epoch.load();
        slot = (int) (e & 1u);
        rcu.readers[slot].fetch_add (1);
        if (rcu.epoch.load() == e)
            return;
        rcu.readers[slot].fetch_sub (1);     // the epoch moved while registering: register again (no pointer read yet)
    }
}

Rcu::ReadScope::~ReadScope() noexcept { rcu.readers[slot].fetch_sub (1); }

void Rcu::retire (std::shared_ptr<const void> p)
{
    if (p == nullptr)
        return;
    const std::lock_guard<std::mutex> l (retiredMutex);
    retired.push_back (std::move (p));
}

bool Rcu::hasRetired() const
{
    const std::lock_guard<std::mutex> l (retiredMutex);
    return ! retired.empty();
}

void Rcu::reclaim()
{
    const std::lock_guard<std::mutex> serial (reclaimMutex);
    std::vector<std::shared_ptr<const void>> toFree;
    {
        const std::lock_guard<std::mutex> l (retiredMutex);
        toFree.swap (retired);
    }
    if (toFree.empty())
        return;
    // everything in toFree was unpublished before this point: once the readers registered in the current epoch
    // have left, nobody can still hold a raw pointer to it
    const uint32_t e = epoch.load();
    epoch.store (e + 1);
    while (readers[e & 1u].load() != 0)
        std::this_thread::sleep_for (std::chrono::microseconds (200));
    toFree.clear();
}

//==============================================================================
void JobTicket::run() noexcept
{
    try
    {
        juce::ScopedNoDenormals noDenormals;
        // the ticket outlives the job (its key says what was made last): its inputs, the source blocks above all, go
        // when it is done
        const auto w = std::move (work);
        work = nullptr;
        if (w)
            w (*this);
    }
    catch (...)
    {
        // the work function reports its own errors; this only keeps an unexpected exception out of the host
        setOutcome (failed);
    }
    if (getOutcome() == none)
        setOutcome (isCancelled() ? cancelled : superseded);
    state.store (finished);
}

//==============================================================================
struct JobRunner::Shared
{
    std::mutex mutex;
    std::condition_variable cv;
    int queued = 0, running = 0;
    std::vector<std::weak_ptr<JobTicket>> tickets;
};

namespace
{
    std::shared_ptr<juce::ThreadPool> acquireSharedPool (bool quick)
    {
        static std::mutex m;
        static std::weak_ptr<juce::ThreadPool> weakPools[2];
        const std::lock_guard<std::mutex> l (m);
        auto& weak = weakPools[quick ? 1 : 0];
        auto p = weak.lock();
        if (p == nullptr)
        {
            const int threads = quick ? 2 : juce::jlimit (2, 4, juce::SystemStats::getNumCpus() - 2);
            p = std::make_shared<juce::ThreadPool> (juce::ThreadPoolOptions{}
                                                        .withThreadName (quick ? "Nazori reader" : "Nazori worker")
                                                        .withNumberOfThreads (threads)
                                                        .withDesiredThreadPriority (juce::Thread::Priority::normal));
            weak = p;
        }
        return p;
    }
}

JobRunner::JobRunner() : shared (std::make_shared<Shared>()) {}

JobRunner::~JobRunner()
{
    cancelAllAndWait (3000);
    pool.reset();
    quickPool.reset();
}

void JobRunner::submit (std::shared_ptr<JobTicket> t, bool quick)
{
    if (t == nullptr)
        return;
    auto& lanePool = quick ? quickPool : pool;
    if (lanePool == nullptr)
        lanePool = acquireSharedPool (quick);      // created on the first job, not at plug-in scan time
    {
        const std::lock_guard<std::mutex> l (shared->mutex);
        ++shared->queued;
        shared->tickets.erase (std::remove_if (shared->tickets.begin(), shared->tickets.end(),
                                               [] (const std::weak_ptr<JobTicket>& w) { return w.expired(); }),
                               shared->tickets.end());
        shared->tickets.push_back (t);
    }
    auto s = shared;
    lanePool->addJob ([t, s]
    {
        bool claimed = false;
        {
            // claiming and counting under one lock: cancelAllAndWait() sees either a queued ticket it can drop, or a
            // running one it must wait for
            const std::lock_guard<std::mutex> l (s->mutex);
            --s->queued;
            claimed = t->tryClaim();
            if (claimed)
                ++s->running;
        }
        if (claimed)
        {
            t->run();
            const std::lock_guard<std::mutex> l (s->mutex);
            --s->running;
        }
        s->cv.notify_all();
        return juce::ThreadPoolJob::jobHasFinished;
    });
}

void JobRunner::cancelAllAndWait (int timeoutMs)
{
    std::unique_lock<std::mutex> l (shared->mutex);
    for (auto& w : shared->tickets)
        if (auto t = w.lock())
        {
            t->cancel();
            if (t->tryClaim())
                t->finishUnrun();       // not started: never runs (its pool job finds it claimed and returns)
        }
    shared->tickets.clear();
    shared->cv.wait_for (l, std::chrono::milliseconds (timeoutMs), [this] { return shared->running == 0; });
}

int JobRunner::outstanding() const noexcept
{
    const std::lock_guard<std::mutex> l (shared->mutex);
    int n = shared->running;
    for (const auto& w : shared->tickets)
        if (auto t = w.lock())
            n += t->getState() == JobTicket::queued ? 1 : 0;
    return n;
}

//==============================================================================
bool AnalysisCache::findLocked (uint64_t key, Analysis& out)
{
    for (auto it = entries.begin(); it != entries.end(); ++it)
        if (it->key == key)
        {
            out = it->analysis;
            entries.splice (entries.begin(), entries, it);
            return true;
        }
    return false;
}

void AnalysisCache::putLocked (uint64_t key, const Analysis& a, const std::vector<uint64_t>& sources)
{
    for (auto it = entries.begin(); it != entries.end(); ++it)
        if (it->key == key)
        {
            totalBytes -= it->bytes;
            entries.erase (it);
            break;
        }
    Entry e;
    e.key = key;
    e.analysis = a;
    e.bytes = a.memoryBytes();
    e.sources = sources;
    totalBytes += e.bytes;
    entries.push_front (std::move (e));
    while (entries.size() > 1 && (entries.size() > kMaxEntries || totalBytes > kMaxBytes))
    {
        totalBytes -= entries.back().bytes;
        entries.pop_back();
    }
}

bool AnalysisCache::find (uint64_t key, Analysis& out)
{
    const std::lock_guard<std::mutex> l (mutex);
    return findLocked (key, out);
}

bool AnalysisCache::contains (uint64_t key) const
{
    const std::lock_guard<std::mutex> l (mutex);
    for (const auto& e : entries)
        if (e.key == key)
            return true;
    return false;
}

void AnalysisCache::put (uint64_t key, const Analysis& a, const std::vector<uint64_t>& sources)
{
    if (a.isEmpty())
        return;
    const std::lock_guard<std::mutex> l (mutex);
    putLocked (key, a, sources);
}

void AnalysisCache::clear()
{
    const std::lock_guard<std::mutex> l (mutex);
    entries.clear();
    totalBytes = 0;
}

void AnalysisCache::dropSource (uint64_t sourceUid)
{
    const std::lock_guard<std::mutex> l (mutex);
    for (auto it = entries.begin(); it != entries.end();)
        if (std::find (it->sources.begin(), it->sources.end(), sourceUid) != it->sources.end())
        {
            totalBytes -= it->bytes;
            it = entries.erase (it);
        }
        else
            ++it;
}

AnalysisCache::Claim AnalysisCache::claim (uint64_t key, Analysis& out)
{
    const std::lock_guard<std::mutex> l (mutex);
    if (findLocked (key, out))
        return Claim::found;
    if (std::find (inFlight.begin(), inFlight.end(), key) != inFlight.end())
        return Claim::busy;
    inFlight.push_back (key);
    return Claim::compute;
}

void AnalysisCache::finish (uint64_t key, const Analysis* result, const std::vector<uint64_t>& sources)
{
    {
        const std::lock_guard<std::mutex> l (mutex);
        inFlight.erase (std::remove (inFlight.begin(), inFlight.end(), key), inFlight.end());
        if (result != nullptr && ! result->isEmpty())
            putLocked (key, *result, sources);
    }
    cv.notify_all();
}

bool AnalysisCache::wait (uint64_t key, Analysis& out, const std::function<bool()>& cancelled)
{
    std::unique_lock<std::mutex> l (mutex);
    for (;;)
    {
        if (findLocked (key, out))
            return true;
        if (std::find (inFlight.begin(), inFlight.end(), key) == inFlight.end())
            return false;                       // the one making it gave up
        if (cancelled && cancelled())
            return false;
        cv.wait_for (l, std::chrono::milliseconds (20));
    }
}

size_t AnalysisCache::size() const
{
    const std::lock_guard<std::mutex> l (mutex);
    return entries.size();
}

size_t AnalysisCache::bytes() const
{
    const std::lock_guard<std::mutex> l (mutex);
    return totalBytes;
}

//==============================================================================
MemoryGate::MemoryGate()
{
    // the most one request may ask for: half of the physical memory (the host, other plug-ins and the other jobs
    // need the rest), at least 1 GB
    const auto mb = (size_t) juce::jmax (0, juce::SystemStats::getMemorySizeInMegabytes());
    limit = juce::jmax (size_t (1) << 30, (mb / 2) << 20);
    perEvent = juce::jmax (kBudgetBytes, (mb / 3) << 20);
   #if NAZORI_TEST_HOOKS
    if (juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_HOOKS", {}).isNotEmpty())
    {
        if (const auto v = juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_MEMORY_BUDGET_MB", {}); v.isNotEmpty())
            budget = (size_t) juce::jmax<juce::int64> (1, v.getLargeIntValue()) << 20;
        if (const auto v = juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_MEMORY_LIMIT_MB", {}); v.isNotEmpty())
            limit = (size_t) juce::jmax<juce::int64> (1, v.getLargeIntValue()) << 20;
        if (const auto v = juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_EVENT_LIMIT_MB", {}); v.isNotEmpty())
            perEvent = (size_t) juce::jmax<juce::int64> (1, v.getLargeIntValue()) << 20;
    }
   #endif
}

bool MemoryGate::acquireWithinLimit (size_t bytes, bool mayWait, const std::function<bool()>& cancelled, Hold& out)
{
    if (bytes > limit)
    {
        out.release();
        const std::lock_guard<std::mutex> l (mutex);
        ++refused;
        return false;
    }
    return acquire (bytes, mayWait, cancelled, out);
}

bool EngineBudget::acquire (Stage, int64_t bytes) noexcept
{
    try
    {
        return MemoryGate::instance().acquireWithinLimit ((size_t) std::max<int64_t> (0, bytes), mayWait, cancelled, hold);
    }
    catch (...)
    {
        return false;
    }
}

MemoryGate& MemoryGate::instance()
{
    static MemoryGate g;
    return g;
}

bool MemoryGate::acquire (size_t bytes, bool mayWait, const std::function<bool()>& cancelled, Hold& out)
{
    out.release();
    std::unique_lock<std::mutex> l (mutex);
    if (mayWait && used > 0 && used + bytes > budget)
    {
        ++waited;
        // others hold the budget and this one does not fit next to them: wait (polling 'cancelled')
        while (used > 0 && used + bytes > budget)
        {
            if (cancelled && cancelled())
                return false;
            cv.wait_for (l, std::chrono::milliseconds (20));
        }
    }
    used += bytes;
    peak = std::max (peak, used);
    ++acquired;
    out.bytes = bytes;
    return true;
}

void MemoryGate::giveBack (size_t bytes) noexcept
{
    {
        const std::lock_guard<std::mutex> l (mutex);
        used -= std::min (used, bytes);
    }
    cv.notify_all();
}

void MemoryGate::Hold::release() noexcept
{
    if (bytes != 0)
        MemoryGate::instance().giveBack (bytes);
    bytes = 0;
}

size_t MemoryGate::inUse() const
{
    const std::lock_guard<std::mutex> l (mutex);
    return used;
}

MemoryGate::Stats MemoryGate::stats() const
{
    const std::lock_guard<std::mutex> l (mutex);
    Stats s;
    s.budget = budget;
    s.used = used;
    s.peak = peak;
    s.acquired = acquired;
    s.waited = waited;
    s.limit = limit;
    s.refused = refused;
    return s;
}

//==============================================================================
namespace
{
    uint64_t nextSourceUid() noexcept
    {
        static std::atomic<uint64_t> n { 0 };
        return ++n;
    }
}

std::atomic<int> SourceShared::outOfMemoryReads { 0 };

SourceShared::SourceShared() : uid (nextSourceUid()) {}

uint64_t SourceShared::contentId() const noexcept
{
    Hash64 h;
    h.add ((uint64_t) 0x6e7a5f73726300ull).add (uid).add (generation.load());
    return h.get();
}

uint64_t SourceShared::wantKey() const noexcept
{
    Hash64 h;
    h.add (generation.load());
    for (const auto& w : wants)
        h.add (w.first).add (w.second);
    return h.get();
}

void SourceShared::resetReadFailures() noexcept
{
    readFailures = 0;
    failureKey = 0;
    if (readStatus.load() == (int) ReadStatus::failed)
        readStatus.store ((int) ReadStatus::ok);
}

void SourceShared::noteReadFailure() noexcept
{
    const uint64_t k = wantKey();
    if (failureKey != k)
    {
        failureKey = k;
        readFailures = 0;
    }
    if (++readFailures >= kMaxReadFailures)
        readStatus.store ((int) ReadStatus::failed);
}

bool SourceShared::publishRead (std::shared_ptr<const SourceCache> c, Rcu& rcu)
{
    if (c == nullptr || c->generation != generation.load())
        return false;
    std::vector<std::shared_ptr<const SourceCache>> v;
    if (auto cur = cache.get(); cur != nullptr && cur->generation == c->generation)
        v = cur->parts;
    const auto* added = c.get();
    v.push_back (std::move (c));
    auto next = assemble (std::move (v));
    const bool used = std::any_of (next->parts.begin(), next->parts.end(), [added] (const auto& p) { return p.get() == added; });
    cache.publish (std::move (next), rcu);
    resetReadFailures();
    return used;
}

void SourceShared::dropUnused (Rcu& rcu)
{
    auto cur = cache.get();
    if (cur == nullptr)
        return;
    auto next = assemble (cur->parts);
    if (next->parts.size() != cur->parts.size())
        cache.publish (next->parts.empty() ? nullptr : std::move (next), rcu);
}

std::shared_ptr<const SourceAudio> SourceShared::assemble (std::vector<std::shared_ptr<const SourceCache>> v) const
{
    // of use: a block that holds a wanted range, or that holds a part of one nothing holds yet (an event made longer:
    // what is there plays until the longer read is done); without wants (a bounce outside the scheduler) every block
    auto next = std::make_shared<SourceAudio>();
    next->generation = generation.load();
    auto useful = [this, &v] (const SourceCache& p)
    {
        if (wants.empty())
            return true;
        for (const auto& w : wants)
        {
            if (w.first >= p.end())
                break;                          // (sorted by start)
            if (w.second <= p.start)
                continue;
            if (p.covers (w.first, w.second)
                || std::none_of (v.begin(), v.end(), [&w] (const auto& q) { return q->covers (w.first, w.second); }))
                return true;
        }
        return false;
    };
    for (const auto& p : v)
        if (useful (*p))
            next->parts.push_back (p);
    std::sort (next->parts.begin(), next->parts.end(), [] (const auto& x, const auto& y)
    {
        return x->start < y->start || (x->start == y->start && x->end() > y->end());
    });
    int64_t end = std::numeric_limits<int64_t>::min();
    next->parts.erase (std::remove_if (next->parts.begin(), next->parts.end(), [&end] (const auto& p)
    {
        if (p->end() <= end)
            return true;                        // inside an earlier one
        end = p->end();
        return false;
    }), next->parts.end());
    return next;
}

std::vector<SampleRange> SourceShared::missingWants() const
{
    const auto cur = cache.get();
    if (cur == nullptr || cur->generation != generation.load())
        return wants;
    std::vector<SampleRange> v;
    for (const auto& w : wants)
        if (! cur->covers (w.first, w.second))
            v.push_back (w);
    return v;
}

void SourceShared::normalise (std::vector<SampleRange>& v)
{
    std::sort (v.begin(), v.end(), [] (const SampleRange& x, const SampleRange& y)
    {
        return x.first < y.first || (x.first == y.first && x.second > y.second);
    });
    int64_t end = std::numeric_limits<int64_t>::min();
    v.erase (std::remove_if (v.begin(), v.end(), [&end] (const SampleRange& r)
    {
        if (r.second <= end)
            return true;
        end = r.second;
        return false;
    }), v.end());
}

std::shared_ptr<const SourceCache> SourceShared::readRange (int64_t a, int64_t b, const std::function<bool()>& cancelled,
                                                            ReadResult& why, double progressFrom, double progressTo) noexcept
{
    try
    {
        const uint64_t gen = generation.load();
        const double rate = sampleRate.load();
        const int64_t total = numSamples.load();
        const int numCh = numChannels.load();
        a = std::max<int64_t> (0, a);
        b = std::min (b, total);
        if (numCh <= 0 || total < 0 || ! (rate > 0.0) || b < a)
        {
            why = ReadResult::failed;
            return nullptr;
        }
        if (! hasReader.load())
        {
            why = ReadResult::noReader;
            return nullptr;
        }

       #if NAZORI_TEST_HOOKS
        static const bool failAllocations = juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_HOOKS", {}).isNotEmpty()
                                            && juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_READ_BADALLOC", {}).isNotEmpty();
        if (failAllocations)
            throw std::bad_alloc();
       #endif
        auto c = std::make_shared<SourceCache>();
        c->sampleRate = rate;
        c->numSamples = total;
        c->start = a;
        c->channels.resize ((size_t) numCh);
        for (auto& ch : c->channels)
            ch.resize ((size_t) (b - a));       // may throw std::bad_alloc: caught below, counted as a failure

        constexpr int64_t chunk = 1 << 16;
        std::vector<void*> ptrs ((size_t) numCh);
        for (int64_t pos = a; pos < b; pos += chunk)
        {
            if (cancelled && cancelled())
            {
                why = ReadResult::cancelled;
                return nullptr;
            }
            const int64_t n = std::min (chunk, b - pos);
            for (int ch = 0; ch < numCh; ++ch)
                ptrs[(size_t) ch] = c->channels[(size_t) ch].data() + (pos - a);
            {
                const std::lock_guard<std::mutex> l (readerMutex);
                if (reader == nullptr)
                {
                    why = ReadResult::noReader;
                    return nullptr;
                }
                if (generation.load() != gen)
                {
                    why = ReadResult::stale;
                    return nullptr;
                }
                if (! reader->readAudioSamples (pos, n, ptrs.data()))
                {
                    why = ReadResult::failed;
                    return nullptr;
                }
            }
            // reading is the first fifth of a source's analysis progress (the correction jobs report the rest)
            progress.store (0.2f * (float) (progressFrom + (progressTo - progressFrom)
                                                * (double) (pos + n - a) / (double) std::max<int64_t> (1, b - a)));
        }
        if (generation.load() != gen)
        {
            why = ReadResult::stale;
            return nullptr;
        }
        c->generation = gen;
        c->contentId = contentId();
        why = ReadResult::ok;
        return c;
    }
    catch (const std::bad_alloc&)
    {
        outOfMemoryReads.fetch_add (1);
        why = ReadResult::outOfMemory;
    }
    catch (...)
    {
        why = ReadResult::failed;
    }
    return nullptr;
}

//==============================================================================
const RateCopy* RegionShared::find (const CopySlots& slots, uint64_t key) noexcept
{
    if (key == 0)
        return nullptr;
    for (const auto& s : slots)
        if (const RateCopy* c = s.load(); c != nullptr && c->key == key)
            return c;
    return nullptr;
}

const RateCopy* RegionShared::findStale (double rate, uint64_t placement) const noexcept
{
    if (placement == 0)
        return nullptr;
    for (const auto& s : correctedCopies)
        if (const RateCopy* c = s.load(); c != nullptr && c->rate == rate && c->placementKey == placement)
            return c;
    return nullptr;
}

namespace
{
    /** Puts a copy into one of kRateSlots slots: the one with the same key or rate, else an empty one, else the
        oldest (by stamp). */
    void publishInto (Published<RateCopy>* slots, uint64_t* stamps, uint64_t& stampCounter,
                      std::shared_ptr<const RateCopy> c, Rcu& rcu)
    {
        int pick = -1;
        for (int i = 0; i < kRateSlots && pick < 0; ++i)
            if (auto cur = slots[i].get(); cur != nullptr && (cur->key == c->key || cur->rate == c->rate))
                pick = i;
        for (int i = 0; i < kRateSlots && pick < 0; ++i)
            if (slots[i].get() == nullptr)
                pick = i;
        if (pick < 0)
        {
            pick = 0;
            for (int i = 1; i < kRateSlots; ++i)
                if (stamps[i] < stamps[pick])
                    pick = i;
        }
        stamps[pick] = ++stampCounter;
        slots[pick].publish (std::move (c), rcu);
    }
}

void RegionShared::publishAutomaticCopy (std::shared_ptr<const RateCopy> c, Rcu& rcu)
{
    if (c != nullptr)
        publishInto (automaticCopies, automaticStamps, stampCounter, std::move (c), rcu);
}

void RegionShared::publishCorrected (std::shared_ptr<const CorrectedRender> r, Rcu& rcu)
{
    auto old = corrected.get();
    // a snapshot that plays (not the identity) replaced by another one of the same placement: keep it (and the copies
    // made of it) a little longer, so a renderer that played it in the last block crossfades to the new one
    if (old != nullptr && r != nullptr && ! old->identity && ! r->identity && old->placementKey == r->placementKey
        && old.get() != r.get())
    {
        fadeFrom.publish (old, rcu);
        for (int i = 0; i < kRateSlots; ++i)
        {
            auto c = correctedCopies[i].get();
            fadeFromCopies[i].publish (c != nullptr && c->key == correctedCopyKey (old->hash, c->rate) ? c : nullptr, rcu);
        }
        fadeFromUntilMs.store (juce::Time::getMillisecondCounterHiRes() + kFadeKeepMs);
    }
    corrected.publish (std::move (r), rcu);
}

void RegionShared::expireFade (Rcu& rcu, double nowMs)
{
    const double until = fadeFromUntilMs.load();
    if (until == 0.0 || nowMs < until)
        return;
    const std::lock_guard<std::mutex> l (jobMutex);
    if (fadeFromUntilMs.load() != until)
        return;                         // a newer swap started meanwhile
    fadeFromUntilMs.store (0.0);
    fadeFrom.publish (nullptr, rcu);
    for (auto& s : fadeFromCopies)
        s.publish (nullptr, rcu);
}

void RegionShared::publishCopy (bool correctedCopy, std::shared_ptr<const RateCopy> c, Rcu& rcu)
{
    if (c == nullptr)
        return;
    Published<RateCopy>* slots = correctedCopy ? correctedCopies : passCopies;
    uint64_t* stamps = correctedCopy ? correctedStamps : passStamps;
    int pick = -1;
    for (int i = 0; i < kRateSlots && pick < 0; ++i)
        if (auto cur = slots[i].get(); cur != nullptr && (cur->key == c->key || cur->rate == c->rate))
            pick = i;
    for (int i = 0; i < kRateSlots && pick < 0; ++i)
        if (slots[i].get() == nullptr)
            pick = i;
    if (pick < 0)
    {
        pick = 0;
        for (int i = 1; i < kRateSlots; ++i)
            if (stamps[i] < stamps[pick])
                pick = i;
    }
    stamps[pick] = ++stampCounter;
    slots[pick].publish (std::move (c), rcu);
}

void RegionShared::releaseAll (Rcu& rcu)
{
    for (auto* t : { &correctTicket, &regionTicket, &automaticTicket })
    {
        if (*t != nullptr)
            (*t)->cancel();
        t->reset();
    }
    for (auto& t : copyTickets)
        t->cancel();
    copyTickets.clear();
    corrected.publish (nullptr, rcu);
    automatic.publish (nullptr, rcu);
    fadeFrom.publish (nullptr, rcu);
    fadeFromUntilMs.store (0.0);
    for (auto* slots : { &correctedCopies, &passCopies, &automaticCopies, &fadeFromCopies })
        for (auto& s : *slots)
            s.publish (nullptr, rcu);
    wantedCorrected.store (0);
    wantedPlacement.store (0);
    wantedAutomatic.store (0);
    // (a job that holds the workspace keeps it; jobs never take jobMutex while they hold workspaceMutex)
    if (std::unique_lock<std::mutex> l (workspaceMutex, std::try_to_lock); l.owns_lock())
        workspace.reset();
}

size_t RegionShared::bytes() const
{
    // every chunk once (a patched render shares chunks with the render it was made from, kept for the swap fade)
    std::set<const void*> seen;
    size_t n = 0;
    auto audio = [&seen, &n] (const ChunkedAudio& a)
    {
        for (const auto& ch : a.chunks)
            for (const auto& k : ch)
                if (k != nullptr && seen.insert (k.get()).second)
                    n += k->size() * sizeof (float);
    };
    auto render = [&] (const std::shared_ptr<const CorrectedRender>& c)
    {
        if (c == nullptr || ! seen.insert (c.get()).second)
            return;
        audio (c->audio);
        for (const auto* e : { &c->edgePre, &c->edgePost })
            for (const auto& ch : *e)
                n += ch.size() * sizeof (float);
        if (c->archiveItems != nullptr && seen.insert (c->archiveItems.get()).second)
            for (const auto& it : *c->archiveItems)
                n += it.blob.size();
        if (c->edit != nullptr && seen.insert (c->edit.get()).second)
        {
            const auto& p = c->edit->plan;
            n += (p.outTime.size() + p.shiftCents.size() + p.gainLin.size()) * sizeof (double) + p.rigid.size();
            if (p.layers != nullptr && seen.insert (p.layers.get()).second)
                n += p.layers->memoryBytes();
        }
    };
    render (corrected.get());
    render (automatic.get());
    render (fadeFrom.get());
    for (const auto* slots : { &correctedCopies, &passCopies, &automaticCopies, &fadeFromCopies })
        for (const auto& s : *slots)
            if (auto c = s.get(); c != nullptr && seen.insert (c.get()).second)
                audio (c->audio);
    return n;
}

//==============================================================================
uint64_t correctedCopyKey (uint64_t correctionHash, double rate) noexcept
{
    if (correctionHash == 0)
        return 0;
    Hash64 h;
    h.add ((uint64_t) 0x6e7a5f636f7079ull).add (correctionHash).add (rate);
    return h.get();
}

uint64_t passCopyKey (uint64_t contentId, double rate, double startPB, double durPB, double startMod) noexcept
{
    Hash64 h;
    h.add ((uint64_t) 0x6e7a5f70617373ull).add (contentId).add (rate).add (startPB).add (durPB).add (startMod);
    return h.get();
}

} // namespace nazori
