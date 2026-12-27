#pragma once
#include "document.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// Feature 26 - resource scheduling (deterministic pure model).
//
// Priority classes from highest to lowest:
//   Reveal > fresh visible search > current scan > speculative indexing.
// Provider work runs on its own lane and never waits for OCR. Passive updates use a single
// replaceable pending frame. Automatic scan steps are gated on an accepted alignment plus an
// index commit so the scanner cannot outrun recognition. Memory starts with three resident
// full-resolution buffers plus a separate compact text/anchor budget; OCR intermediates and
// scaled images are counted in the measured working set. Full images are evicted before compact
// text, and a result whose anchor was evicted has its navigation downgraded.

enum class WorkPriority { Reveal = 0, FreshVisibleSearch = 1, CurrentScan = 2, Speculative = 3 };

inline int workPriorityRank(WorkPriority priority) { return static_cast<int>(priority); }

inline const wchar_t* workPriorityName(WorkPriority priority) {
    switch (priority) {
    case WorkPriority::Reveal: return L"reveal";
    case WorkPriority::FreshVisibleSearch: return L"fresh visible search";
    case WorkPriority::CurrentScan: return L"current scan";
    case WorkPriority::Speculative: return L"speculative";
    }
    return L"unknown";
}

// Single replaceable pending slot for passive update frames. Offering a new frame replaces the
// pending one; the previous pending frame is reported back so the caller can count the drop.
class PendingFrameSlot {
    Id frame_{};
    std::size_t replaced_{};
public:
    Id offer(Id frame) {
        const Id previous = frame_;
        frame_ = frame;
        if (previous != 0) ++replaced_;
        return previous;
    }
    Id take() {
        const Id previous = frame_;
        frame_ = 0;
        return previous;
    }
    void clear() { frame_ = 0; }
    bool occupied() const { return frame_ != 0; }
    Id frame() const { return frame_; }
    std::size_t replaced() const { return replaced_; }
};

// Gate for automatic scan steps: the next step is allowed only after both an accepted alignment
// and an index commit for the current view. Initially ready for the first view.
class AutoScanGate {
    bool alignmentAccepted_{true};
    bool indexCommitted_{true};
    std::size_t blocked_{};
    std::size_t steps_{};
public:
    void acceptAlignment() { alignmentAccepted_ = true; }
    void commitIndex() { indexCommitted_ = true; }
    bool ready() const { return alignmentAccepted_ && indexCommitted_; }
    // Starts the next automatic step when both preconditions hold and resets them for the next.
    bool requestStep() {
        if (!ready()) {
            ++blocked_;
            return false;
        }
        alignmentAccepted_ = false;
        indexCommitted_ = false;
        ++steps_;
        return true;
    }
    void reset() {
        alignmentAccepted_ = false;
        indexCommitted_ = false;
    }
    std::size_t blockedAttempts() const { return blocked_; }
    std::size_t steps() const { return steps_; }
};

// Memory configuration. At 1920 x 1080 x 4 bytes a frame is 8,294,400 bytes (~7.91 MiB); three
// resident buffers are 24,883,200 bytes (~23.73 MiB). OCR scratch per active worker counts the
// grayscale intermediate plus a half-scale colour image (two bytes per source pixel).
struct MemoryConfig {
    int frameWidth{1920};
    int frameHeight{1080};
    int bytesPerPixel{4};
    std::size_t residentFrames{3};
    long long compactBudgetBytes{32LL * 1024 * 1024};
    int ocrScratchBytesPerPixel{2};
};

inline long long fullFrameBytes(const MemoryConfig& memory) {
    return static_cast<long long>(memory.frameWidth) * memory.frameHeight * memory.bytesPerPixel;
}

inline long long ocrScratchBytesPerWorker(const MemoryConfig& memory) {
    return static_cast<long long>(memory.frameWidth) * memory.frameHeight *
           memory.ocrScratchBytesPerPixel;
}

// Resident full-resolution frame buffers (bounded LRU). Full images are evicted from here
// first; compact text/anchor records live in a separate budget (CompactIndex).
class FramePool {
    struct Entry {
        Id frame{};
        bool pinned{};
        std::uint64_t lastUse{};
    };
    std::vector<Entry> entries_;
    std::size_t limit_{3};
    long long frameBytes_{};
    std::uint64_t clock_{};
    long long peakBytes_{};
    std::size_t evictions_{};
    std::size_t pinBlocked_{};
public:
    FramePool() = default;
    FramePool(std::size_t limit, long long frameBytes)
        : limit_(std::max<std::size_t>(1, limit)), frameBytes_(std::max<long long>(0, frameBytes)) {}

    // Makes `frame` resident. When the pool is full the least-recently-used unpinned frame is
    // evicted. Returns false (pool unchanged) when every resident frame is pinned.
    bool load(Id frame) {
        for (Entry& entry : entries_) {
            if (entry.frame == frame) {
                entry.lastUse = ++clock_;
                return true;
            }
        }
        if (entries_.size() >= limit_) {
            std::size_t victim = entries_.size();
            for (std::size_t i = 0; i < entries_.size(); ++i) {
                if (entries_[i].pinned) continue;
                if (victim == entries_.size() || entries_[i].lastUse < entries_[victim].lastUse)
                    victim = i;
            }
            if (victim == entries_.size()) {
                ++pinBlocked_;
                return false;
            }
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(victim));
            ++evictions_;
        }
        entries_.push_back({frame, false, ++clock_});
        peakBytes_ = std::max(peakBytes_, bytes());
        return true;
    }
    bool pin(Id frame) {
        for (Entry& entry : entries_) {
            if (entry.frame != frame) continue;
            entry.pinned = true;
            entry.lastUse = ++clock_;
            return true;
        }
        return false;
    }
    void unpin(Id frame) {
        for (Entry& entry : entries_) if (entry.frame == frame) entry.pinned = false;
    }
    bool contains(Id frame) const {
        for (const Entry& entry : entries_) if (entry.frame == frame) return true;
        return false;
    }
    bool pinned(Id frame) const {
        for (const Entry& entry : entries_) if (entry.frame == frame) return entry.pinned;
        return false;
    }
    std::vector<Id> frames() const {
        std::vector<Id> out;
        out.reserve(entries_.size());
        for (const Entry& entry : entries_) out.push_back(entry.frame);
        return out;
    }
    std::size_t size() const { return entries_.size(); }
    std::size_t limit() const { return limit_; }
    long long frameBytes() const { return frameBytes_; }
    long long bytes() const { return static_cast<long long>(entries_.size()) * frameBytes_; }
    long long peakBytes() const { return peakBytes_; }
    std::size_t evictions() const { return evictions_; }
    std::size_t pinBlocked() const { return pinBlocked_; }
};

// Navigation reliability after anchor eviction. A degraded result can no longer be relocated
// exactly by its visual anchor and must be presented as a weaker jump.
enum class NavigationQuality { Reliable, Downgraded };

struct CompactRecord {
    Id frame{};
    long long textBytes{};
    long long anchorBytes{};
    bool anchorPresent{};
    NavigationQuality navigation{NavigationQuality::Reliable};
};

// Compact text/anchor store with its own budget, separate from full-resolution frames. When the
// budget is exceeded the oldest anchors are evicted first (downgrading those results because
// relocation is no longer reliable); only after every anchor is gone are whole text records
// evicted. Full images were already evicted by FramePool before compact text is touched.
class CompactIndex {
    std::vector<CompactRecord> records_;  // oldest first
    long long budget_{};
    long long bytes_{};
    long long peakBytes_{};
    std::size_t evictedRecords_{};
    std::size_t evictedAnchors_{};
    std::size_t downgraded_{};
    void enforceBudget() {
        while (bytes_ > budget_) {
            bool droppedAnchor = false;
            for (CompactRecord& record : records_) {
                if (record.anchorPresent && record.anchorBytes > 0) {
                    record.anchorPresent = false;
                    record.navigation = NavigationQuality::Downgraded;
                    bytes_ -= record.anchorBytes;
                    ++evictedAnchors_;
                    ++downgraded_;
                    droppedAnchor = true;
                    break;
                }
            }
            if (droppedAnchor) continue;
            if (records_.empty()) { bytes_ = 0; break; }
            const long long remaining = records_.front().anchorPresent
                                            ? records_.front().textBytes + records_.front().anchorBytes
                                            : records_.front().textBytes;
            bytes_ -= remaining;
            if (bytes_ < 0) bytes_ = 0;
            records_.erase(records_.begin());
            ++evictedRecords_;
        }
        peakBytes_ = std::max(peakBytes_, bytes_);
    }
public:
    explicit CompactIndex(long long budget = 32LL * 1024 * 1024)
        : budget_(std::max<long long>(0, budget)) {}

    void store(CompactRecord record) {
        for (auto it = records_.begin(); it != records_.end(); ++it) {
            if (it->frame != record.frame) continue;
            bytes_ -= it->textBytes + (it->anchorPresent ? it->anchorBytes : 0);
            records_.erase(it);
            break;
        }
        record.anchorPresent = record.anchorPresent && record.anchorBytes > 0;
        if (!record.anchorPresent && record.navigation == NavigationQuality::Reliable) {
            record.navigation = NavigationQuality::Downgraded;
            ++downgraded_;
        }
        bytes_ += record.textBytes + (record.anchorPresent ? record.anchorBytes : 0);
        records_.push_back(record);
        enforceBudget();
    }

    const CompactRecord* record(Id frame) const {
        for (const CompactRecord& entry : records_) if (entry.frame == frame) return &entry;
        return nullptr;
    }
    bool hasRecord(Id frame) const { return record(frame) != nullptr; }
    bool hasAnchor(Id frame) const {
        const CompactRecord* entry = record(frame);
        return entry && entry->anchorPresent;
    }
    std::optional<NavigationQuality> navigationFor(Id frame) const {
        const CompactRecord* entry = record(frame);
        if (!entry) return std::nullopt;
        return entry->navigation;
    }
    std::size_t recordCount() const { return records_.size(); }
    long long bytes() const { return bytes_; }
    long long budget() const { return budget_; }
    long long peakBytes() const { return peakBytes_; }
    std::size_t evictedRecords() const { return evictedRecords_; }
    std::size_t evictedAnchors() const { return evictedAnchors_; }
    std::size_t downgradedResults() const { return downgraded_; }
};

// Peak working-set accounting: resident full frames + active OCR scratch + compact text/anchors.
class WorkingSetMeter {
    long long peakTotal_{};
    long long peakFrames_{};
    long long peakScratch_{};
    long long peakCompact_{};
public:
    void observe(long long frameBytes, long long scratchBytes, long long compactBytes) {
        peakTotal_ = std::max(peakTotal_, frameBytes + scratchBytes + compactBytes);
        peakFrames_ = std::max(peakFrames_, frameBytes);
        peakScratch_ = std::max(peakScratch_, scratchBytes);
        peakCompact_ = std::max(peakCompact_, compactBytes);
    }
    long long peakBytes() const { return peakTotal_; }
    long long peakFrames() const { return peakFrames_; }
    long long peakScratch() const { return peakScratch_; }
    long long peakCompact() const { return peakCompact_; }
};

enum class WorkKind { Provider, Ocr };

struct WorkRequest {
    Id id{};                    // 0 -> scheduler assigns a unique id
    WorkKind kind{WorkKind::Ocr};
    WorkPriority priority{WorkPriority::CurrentScan};
    Id frame{};                 // frame identity for OCR work
    int serviceMs{1};           // total work in worker-milliseconds
    bool passive{false};        // passive update: single replaceable pending frame
};

struct CompletedWork {
    Id id{};
    WorkRequest request{};
    int completedAtMs{};
    bool cancelled{};
};

// Deterministic scheduler for OCR work units and an independent provider lane. OCR jobs can use
// every idle OCR worker as parallel strips; higher-priority queued work preempts lower-priority
// active work at quantum boundaries, which also bounds cancellation latency.
class ResourceScheduler {
public:
    struct Job {
        Id id{};
        WorkRequest request{};
        int remainingMs{};
        int workers{};
        bool active{};
        bool cancelRequested{};
        std::uint64_t seq{};
    };
private:
    struct ProviderJob {
        WorkRequest request{};
        int remainingMs{};
        int submittedAtMs{};
    };
    int workers_{1};
    int quantumMs_{4};
    int now_{};
    MemoryConfig memory_{};
    FramePool frames_;
    std::vector<Job> jobs_;
    std::vector<ProviderJob> providerQueue_;
    std::optional<ProviderJob> providerActive_;
    std::vector<CompletedWork> completed_;
    std::vector<CompletedWork> history_;
    Id nextId_{1};
    std::uint64_t nextSeq_{};
    Id pendingPassiveJobId_{};
    std::size_t preemptions_{};
    std::size_t promotions_{};
    std::size_t mergedSubmissions_{};
    std::size_t cancelledJobs_{};
    std::size_t droppedPassiveFrames_{};
    std::size_t providerCompleted_{};
    std::size_t frameWaitEvents_{};
    int maxProviderLatencyMs_{};

    // Removes one job. `cancelled` marks the completed record; `notify` pushes to the takeable
    // completion list; `passiveDrop` counts a replaced/dropped passive frame.
    bool eraseJob(Id id, bool cancelled, bool notify, bool passiveDrop) {
        for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
            if (it->id != id) continue;
            if (it->active && it->request.frame != 0) frames_.unpin(it->request.frame);
            if (pendingPassiveJobId_ == id) pendingPassiveJobId_ = 0;
            const CompletedWork done{it->id, it->request, now_, cancelled || passiveDrop};
            if (!passiveDrop) {
                if (cancelled) ++cancelledJobs_;
                history_.push_back(done);
            } else {
                ++droppedPassiveFrames_;
            }
            if (notify) completed_.push_back(done);
            jobs_.erase(it);
            return true;
        }
        return false;
    }

    void assignIdle() {
        int used = 0;
        for (const Job& job : jobs_) if (job.active) used += job.workers;
        while (used < workers_) {
            std::size_t best = jobs_.size();
            for (std::size_t i = 0; i < jobs_.size(); ++i) {
                const Job& job = jobs_[i];
                if (job.active || job.cancelRequested) continue;
                if (best == jobs_.size() ||
                    workPriorityRank(job.request.priority) <
                        workPriorityRank(jobs_[best].request.priority) ||
                    (job.request.priority == jobs_[best].request.priority &&
                     job.seq < jobs_[best].seq))
                    best = i;
            }
            if (best == jobs_.size()) break;
            Job& job = jobs_[best];
            if (job.request.frame != 0) {
                if (!frames_.contains(job.request.frame)) {
                    if (!frames_.load(job.request.frame)) {
                        ++frameWaitEvents_;
                        break;
                    }
                }
                frames_.pin(job.request.frame);
            }
            const int available = workers_ - used;
            job.active = true;
            job.workers = available;
            used += available;
            if (job.request.passive && pendingPassiveJobId_ == job.id) pendingPassiveJobId_ = 0;
        }
    }

    void completeFinished() {
        std::vector<Id> finished;
        for (const Job& job : jobs_)
            if (job.active && job.remainingMs <= 0) finished.push_back(job.id);
        for (Id id : finished) {
            for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
                if (it->id != id) continue;
                const bool cancelled = it->cancelRequested;
                if (it->active && it->request.frame != 0) frames_.unpin(it->request.frame);
                if (pendingPassiveJobId_ == id) pendingPassiveJobId_ = 0;
                const CompletedWork done{it->id, it->request, now_, cancelled};
                if (cancelled) ++cancelledJobs_;
                completed_.push_back(done);
                history_.push_back(done);
                jobs_.erase(it);
                break;
            }
        }
    }

    void retireCancelled() {
        std::vector<Id> ids;
        for (const Job& job : jobs_)
            if (job.active && job.cancelRequested) ids.push_back(job.id);
        for (Id id : ids) eraseJob(id, true, true, false);
    }

    void preemptLowerPriority() {
        bool changed = true;
        while (changed) {
            changed = false;
            std::size_t pendingIndex = jobs_.size();
            for (std::size_t i = 0; i < jobs_.size(); ++i) {
                const Job& job = jobs_[i];
                if (job.active || job.cancelRequested) continue;
                if (pendingIndex == jobs_.size() ||
                    workPriorityRank(job.request.priority) <
                        workPriorityRank(jobs_[pendingIndex].request.priority) ||
                    (job.request.priority == jobs_[pendingIndex].request.priority &&
                     job.seq < jobs_[pendingIndex].seq))
                    pendingIndex = i;
            }
            if (pendingIndex == jobs_.size()) break;
            std::size_t worstIndex = jobs_.size();
            for (std::size_t i = 0; i < jobs_.size(); ++i) {
                const Job& job = jobs_[i];
                if (!job.active) continue;
                if (worstIndex == jobs_.size() ||
                    workPriorityRank(job.request.priority) >
                        workPriorityRank(jobs_[worstIndex].request.priority) ||
                    (job.request.priority == jobs_[worstIndex].request.priority &&
                     job.seq > jobs_[worstIndex].seq))
                    worstIndex = i;
            }
            if (worstIndex == jobs_.size()) break;
            if (workPriorityRank(jobs_[worstIndex].request.priority) <=
                workPriorityRank(jobs_[pendingIndex].request.priority))
                break;
            if (jobs_[worstIndex].request.passive) {
                // Passive work is replaceable; a preempted passive job is dropped.
                eraseJob(jobs_[worstIndex].id, true, false, true);
            } else {
                frames_.unpin(jobs_[worstIndex].request.frame);
                jobs_[worstIndex].active = false;
                jobs_[worstIndex].workers = 0;
                ++preemptions_;
            }
            changed = true;
        }
    }

    void advanceProvider() {
        if (!providerActive_) {
            if (providerQueue_.empty()) return;
            std::size_t best = 0;
            for (std::size_t i = 1; i < providerQueue_.size(); ++i) {
                const ProviderJob& a = providerQueue_[i];
                const ProviderJob& b = providerQueue_[best];
                if (workPriorityRank(a.request.priority) < workPriorityRank(b.request.priority) ||
                    (a.request.priority == b.request.priority && a.request.id < b.request.id))
                    best = i;
            }
            providerActive_ = providerQueue_[best];
            providerQueue_.erase(providerQueue_.begin() + static_cast<std::ptrdiff_t>(best));
        }
        --providerActive_->remainingMs;
        if (providerActive_->remainingMs <= 0) {
            const ProviderJob done = *providerActive_;
            providerActive_.reset();
            ++providerCompleted_;
            maxProviderLatencyMs_ =
                std::max(maxProviderLatencyMs_, now_ - done.submittedAtMs);
            const CompletedWork work{done.request.id, done.request, now_, false};
            completed_.push_back(work);
            history_.push_back(work);
        }
    }
public:
    ResourceScheduler(int ocrWorkers, int quantumMs, MemoryConfig memory = {})
        : workers_(std::max(1, ocrWorkers)),
          quantumMs_(std::max(1, quantumMs)),
          memory_(memory),
          frames_(memory.residentFrames, fullFrameBytes(memory)) {}

    int now() const { return now_; }
    int workers() const { return workers_; }
    int quantumMs() const { return quantumMs_; }
    const MemoryConfig& memory() const { return memory_; }
    FramePool& framePool() { return frames_; }
    const FramePool& framePool() const { return frames_; }

    Id submit(WorkRequest request) {
        if (request.id == 0) request.id = nextId_++;
        request.serviceMs = std::max(1, request.serviceMs);
        if (request.kind == WorkKind::Provider) {
            providerQueue_.push_back({request, request.serviceMs, now_});
            return request.id;
        }
        if (request.passive) {
            // Single replaceable pending passive frame: a newer frame replaces the pending one.
            if (pendingPassiveJobId_ != 0) {
                const Id old = pendingPassiveJobId_;
                pendingPassiveJobId_ = 0;
                eraseJob(old, true, false, true);
            }
            Job job;
            job.id = request.id;
            job.request = request;
            job.remainingMs = request.serviceMs;
            job.seq = nextSeq_++;
            jobs_.push_back(job);
            pendingPassiveJobId_ = job.id;
            assignIdle();
            return job.id;
        }
        // Same-frame OCR coalescing: promote an existing lower-or-equal priority job instead of
        // duplicating OCR work for the same frame.
        if (request.frame != 0) {
            for (Job& job : jobs_) {
                if (job.request.kind != WorkKind::Ocr || job.request.passive ||
                    job.cancelRequested || job.request.frame != request.frame)
                    continue;
                if (workPriorityRank(job.request.priority) >= workPriorityRank(request.priority)) {
                    if (workPriorityRank(job.request.priority) >
                        workPriorityRank(request.priority)) {
                        job.request.priority = request.priority;
                        ++promotions_;
                    }
                    ++mergedSubmissions_;
                    assignIdle();
                    return job.id;
                }
            }
        }
        Job job;
        job.id = request.id;
        job.request = request;
        job.remainingMs = request.serviceMs;
        job.seq = nextSeq_++;
        jobs_.push_back(job);
        assignIdle();
        return job.id;
    }

    // Advances simulated time by `ms`. Active OCR jobs progress by their assigned workers; at
    // every quantum boundary cancelled work is retired and higher-priority work preempts lower.
    void advance(int ms) {
        for (int step = 0; step < ms; ++step) {
            ++now_;
            advanceProvider();
            for (Job& job : jobs_) if (job.active) job.remainingMs -= job.workers;
            completeFinished();
            if (now_ % quantumMs_ == 0) {
                retireCancelled();
                preemptLowerPriority();
            }
            assignIdle();
        }
    }

    // Cancels pending work with priority rank >= threshold at once and marks active such work to
    // stop at the next quantum boundary. Higher-priority work is untouched.
    std::size_t cancelAtOrBelow(WorkPriority minimumPriority) {
        const int threshold = workPriorityRank(minimumPriority);
        const std::vector<Job> snapshot = jobs_;
        std::size_t affected = 0;
        for (const Job& job : snapshot) {
            if (workPriorityRank(job.request.priority) < threshold) continue;
            if (job.active) continue;
            if (eraseJob(job.id, true, true, false)) ++affected;
        }
        for (Job& job : jobs_) {
            if (job.active && workPriorityRank(job.request.priority) >= threshold &&
                !job.cancelRequested) {
                job.cancelRequested = true;
                ++affected;
            }
        }
        return affected;
    }
    std::size_t cancelScan() { return cancelAtOrBelow(WorkPriority::CurrentScan); }
    std::size_t cancelAll() { return cancelAtOrBelow(WorkPriority::Reveal); }

    std::size_t pendingOcrCount() const {
        std::size_t count = 0;
        for (const Job& job : jobs_) if (!job.active) ++count;
        return count;
    }
    std::size_t activeOcrCount() const {
        std::size_t count = 0;
        for (const Job& job : jobs_) if (job.active) ++count;
        return count;
    }
    std::size_t outstandingOcr() const { return jobs_.size(); }
    int activeOcrWorkers() const {
        int total = 0;
        for (const Job& job : jobs_) if (job.active) total += job.workers;
        return total;
    }
    long long activeScratchBytes() const {
        return static_cast<long long>(activeOcrWorkers()) * ocrScratchBytesPerWorker(memory_);
    }
    std::size_t scanWorkRemaining() const {
        std::size_t count = 0;
        for (const Job& job : jobs_)
            if (workPriorityRank(job.request.priority) >= workPriorityRank(WorkPriority::CurrentScan))
                ++count;
        return count;
    }
    bool containedPassivePending() const { return pendingPassiveJobId_ != 0; }

    std::vector<CompletedWork> takeCompleted() {
        std::vector<CompletedWork> out;
        out.swap(completed_);
        return out;
    }
    const std::vector<CompletedWork>& history() const { return history_; }
    std::size_t preemptions() const { return preemptions_; }
    std::size_t promotions() const { return promotions_; }
    std::size_t mergedSubmissions() const { return mergedSubmissions_; }
    std::size_t cancelledJobs() const { return cancelledJobs_; }
    std::size_t droppedPassiveFrames() const { return droppedPassiveFrames_; }
    std::size_t providerCompleted() const { return providerCompleted_; }
    std::size_t frameWaitEvents() const { return frameWaitEvents_; }
    int maxProviderLatencyMs() const { return maxProviderLatencyMs_; }
};

// ---------------------------------------------------------------------------------------------
// Deterministic workload: the same 100-view scan with slow OCR, a typing burst, passive update
// frames and an optional user cancel. Run with one OCR worker and with the parallel path
// (multiple workers splitting each frame's OCR) on the same configuration to compare metrics.
// ---------------------------------------------------------------------------------------------

struct ScenarioConfig {
    int views{100};
    int ocrWorkers{1};
    int ocrMsPerView{40};          // slow OCR (worker-milliseconds per view)
    int captureMs{2};              // capture + accepted alignment
    int indexCommitMs{2};          // index commit after OCR finishes
    int searchMs{1};               // searching already-recognized visible text
    int keystrokes{12};            // burst of typing
    int typingStartMs{200};
    int typingIntervalMs{25};
    int cancelAtMs{610};           // -1 disables cancellation
    int passiveEveryMs{10};        // passive update frames arrive this often during the scan
    int passiveServiceMs{8};
    int providerMs{3};             // independent provider query at typing start
    int quantumMs{4};
    long long textBytesPerView{4096};
    long long anchorBytesPerView{1024};
    MemoryConfig memory{};
};

struct ScenarioMetrics {
    int ocrWorkers{};
    int views{};
    std::size_t viewsCompleted{};
    bool cancelled{};
    int scanDurationMs{};
    int finishTimeMs{};
    int peakPendingOcrJobs{};
    int peakOutstandingOcrJobs{};
    std::size_t peakResidentFrames{};
    long long peakWorkingSetBytes{};
    long long peakFrameBytes{};
    long long peakScratchBytes{};
    long long peakCompactBytes{};
    std::size_t frameEvictions{};
    std::size_t compactAnchorEvictions{};
    std::size_t compactRecordEvictions{};
    std::size_t downgradedResults{};
    int timeToCancelMs{};
    int maxInputLatencyMs{};
    int totalInputLatencyMs{};
    int averageInputLatencyMs{};
    std::size_t keystrokes{};
    std::size_t keystrokesPublished{};
    std::size_t droppedPassiveFrames{};
    std::size_t cancelledJobs{};
    std::size_t preemptions{};
    std::size_t promotions{};
    std::size_t mergedSubmissions{};
    std::size_t providerJobsCompleted{};
    int maxProviderLatencyMs{};
    std::size_t gateBlockedAttempts{};
};

inline ScenarioMetrics runSchedulingScenario(const ScenarioConfig& config) {
    ScenarioMetrics metrics;
    metrics.ocrWorkers = config.ocrWorkers;
    metrics.views = config.views;
    metrics.keystrokes = config.keystrokes > 0 ? static_cast<std::size_t>(config.keystrokes) : 0;
    ResourceScheduler scheduler(config.ocrWorkers, config.quantumMs, config.memory);
    CompactIndex compact(config.memory.compactBudgetBytes);
    WorkingSetMeter meter;
    AutoScanGate gate;

    enum class Phase { Idle, Capturing, OcrPending, Committing, Done };
    Phase phase = Phase::Idle;
    int phaseUntil = 0;
    int nextView = 0;
    int currentView = -1;
    bool scanActive = true;
    bool cancelIssued = false;
    int cancelStartMs = -1;
    bool cancelLatencyRecorded = false;
    const int viewCount = std::max(0, config.views);
    std::vector<bool> recognized(static_cast<std::size_t>(viewCount), false);

    struct Keystroke {
        int time{};
        int publishTime{-1};
        int waitingFrame{-1};
        bool published{};
    };
    std::vector<Keystroke> keys;
    for (int i = 0; i < config.keystrokes; ++i)
        keys.push_back({config.typingStartMs + i * config.typingIntervalMs, -1, -1, false});
    std::size_t publishedKeys = 0;

    auto allKeysPublished = [&]() {
        for (const Keystroke& key : keys) if (!key.published) return false;
        return true;
    };
    auto publishReady = [&](int t) {
        for (Keystroke& key : keys) {
            if (key.published || key.publishTime < 0 || key.publishTime > t) continue;
            key.published = true;
            ++publishedKeys;
            ++metrics.keystrokesPublished;
            const int latency = key.publishTime - key.time;
            metrics.totalInputLatencyMs += latency;
            metrics.maxInputLatencyMs = std::max(metrics.maxInputLatencyMs, latency);
        }
    };

    int passiveSeq = 0;
    bool providerPending = config.keystrokes > 0;
    const int horizon = 60000;
    for (int t = 0; t <= horizon; ++t) {
        publishReady(t);

        // Independent provider query at typing start: never waits behind OCR.
        if (providerPending && t == config.typingStartMs) {
            WorkRequest request;
            request.kind = WorkKind::Provider;
            request.priority = WorkPriority::Reveal;
            request.serviceMs = config.providerMs;
            scheduler.submit(request);
            providerPending = false;
        }

        // Typing burst: each keystroke runs a fresh visible search over the current visible view.
        for (Keystroke& key : keys) {
            if (key.time != t || key.publishTime >= 0 || key.waitingFrame >= 0) continue;
            if (currentView >= 0 && currentView < viewCount && recognized[currentView]) {
                key.publishTime = t + config.searchMs;
            } else if (currentView >= 0 && currentView < viewCount) {
                WorkRequest request;
                request.kind = WorkKind::Ocr;
                request.priority = WorkPriority::FreshVisibleSearch;
                request.frame = static_cast<Id>(currentView + 1);
                request.serviceMs = config.ocrMsPerView;
                scheduler.submit(request);  // promotes the scan job for the same frame
                key.waitingFrame = currentView;
            } else {
                key.publishTime = t + config.searchMs;
            }
        }

        // Passive update frames: single replaceable pending frame at speculative priority.
        if (scanActive && config.passiveEveryMs > 0 && t % config.passiveEveryMs == 0) {
            WorkRequest request;
            request.kind = WorkKind::Ocr;
            request.priority = WorkPriority::Speculative;
            request.passive = true;
            request.frame = 100000 + static_cast<Id>(++passiveSeq);
            request.serviceMs = config.passiveServiceMs;
            scheduler.submit(request);
        }

        // Automatic scan: gated on accepted alignment + index commit before the next step.
        if (scanActive) {
            if (phase == Phase::Idle && nextView < viewCount) {
                if (gate.requestStep()) {
                    currentView = nextView;
                    ++nextView;
                    scheduler.framePool().load(static_cast<Id>(currentView + 1));
                    phase = Phase::Capturing;
                    phaseUntil = t + config.captureMs;
                }
            }
            if (phase == Phase::Capturing && t >= phaseUntil) {
                gate.acceptAlignment();
                WorkRequest request;
                request.kind = WorkKind::Ocr;
                request.priority = WorkPriority::CurrentScan;
                request.frame = static_cast<Id>(currentView + 1);
                request.serviceMs = config.ocrMsPerView;
                scheduler.submit(request);
                phase = Phase::OcrPending;
            }
            if (phase == Phase::Committing && t >= phaseUntil) {
                CompactRecord record;
                record.frame = static_cast<Id>(currentView + 1);
                record.textBytes = config.textBytesPerView;
                record.anchorBytes = config.anchorBytesPerView;
                record.anchorPresent = true;
                compact.store(record);
                gate.commitIndex();
                phase = Phase::Idle;
                ++metrics.viewsCompleted;
                if (nextView >= viewCount) {
                    phase = Phase::Done;
                    scanActive = false;
                    metrics.scanDurationMs = t;
                }
            }
        }

        // User cancel: scan and speculative work stop; fresh visible search keeps running.
        if (config.cancelAtMs >= 0 && !cancelIssued && t == config.cancelAtMs && scanActive) {
            cancelIssued = true;
            metrics.cancelled = true;
            cancelStartMs = t;
            scheduler.cancelScan();
            if (phase != Phase::Idle && phase != Phase::Done) phase = Phase::Done;
            scanActive = false;
            metrics.scanDurationMs = t;
        }
        if (cancelIssued && !cancelLatencyRecorded && scheduler.scanWorkRemaining() == 0) {
            metrics.timeToCancelMs = t - cancelStartMs;
            cancelLatencyRecorded = true;
        }

        // Sample the working set and queue lengths for this millisecond.
        metrics.peakPendingOcrJobs = std::max(metrics.peakPendingOcrJobs,
                                              static_cast<int>(scheduler.pendingOcrCount()));
        metrics.peakOutstandingOcrJobs = std::max(metrics.peakOutstandingOcrJobs,
                                                  static_cast<int>(scheduler.outstandingOcr()));
        metrics.peakResidentFrames =
            std::max(metrics.peakResidentFrames, scheduler.framePool().size());
        meter.observe(scheduler.framePool().bytes(), scheduler.activeScratchBytes(),
                      compact.bytes());

        const bool cancelledClear = !cancelIssued || cancelLatencyRecorded;
        if (!scanActive && allKeysPublished() && cancelledClear &&
            scheduler.outstandingOcr() == 0) {
            metrics.finishTimeMs = t;
            break;
        }

        scheduler.advance(1);
        // Handle completions at time t + 1 (scheduler.now() == t + 1).
        const std::vector<CompletedWork> done = scheduler.takeCompleted();
        for (const CompletedWork& work : done) {
            if (work.cancelled || work.request.kind != WorkKind::Ocr) continue;
            if (work.request.passive || work.request.frame == 0) continue;
            const int view = static_cast<int>(work.request.frame) - 1;
            if (view < 0 || view >= viewCount) continue;
            recognized[static_cast<std::size_t>(view)] = true;
            for (Keystroke& key : keys) {
                if (!key.published && key.waitingFrame == view && key.publishTime < 0)
                    key.publishTime = work.completedAtMs + config.searchMs;
            }
            if (scanActive && phase == Phase::OcrPending && currentView == view) {
                phase = Phase::Committing;
                phaseUntil = work.completedAtMs + config.indexCommitMs;
            }
        }
    }

    metrics.peakWorkingSetBytes = meter.peakBytes();
    metrics.peakFrameBytes = meter.peakFrames();
    metrics.peakScratchBytes = meter.peakScratch();
    metrics.peakCompactBytes = meter.peakCompact();
    metrics.frameEvictions = scheduler.framePool().evictions();
    metrics.compactAnchorEvictions = compact.evictedAnchors();
    metrics.compactRecordEvictions = compact.evictedRecords();
    metrics.downgradedResults = compact.downgradedResults();
    metrics.droppedPassiveFrames = scheduler.droppedPassiveFrames();
    metrics.cancelledJobs = scheduler.cancelledJobs();
    metrics.preemptions = scheduler.preemptions();
    metrics.promotions = scheduler.promotions();
    metrics.mergedSubmissions = scheduler.mergedSubmissions();
    metrics.providerJobsCompleted = scheduler.providerCompleted();
    metrics.maxProviderLatencyMs = scheduler.maxProviderLatencyMs();
    metrics.gateBlockedAttempts = gate.blockedAttempts();
    if (metrics.keystrokesPublished > 0)
        metrics.averageInputLatencyMs =
            metrics.totalInputLatencyMs / static_cast<int>(metrics.keystrokesPublished);
    (void)publishedKeys;
    return metrics;
}

}  // namespace vf
