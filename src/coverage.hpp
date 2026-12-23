#pragma once
#include "progress.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Boundary evidence
// ---------------------------------------------------------------------------------------------

enum class CoverageSide { Top, Bottom };

// Evidence at one document edge. Only a ProviderBoundary can prove the document ends; stationary
// captures (NoFurtherMovement) justify stopping but cannot establish completion.
enum class BoundaryEvidence { Unknown, NoFurtherMovement, ProviderBoundary };

struct BoundaryMark {
    BoundaryEvidence evidence{BoundaryEvidence::Unknown};
    std::int64_t position{};
    bool known() const { return evidence != BoundaryEvidence::Unknown; }
    bool provider() const { return evidence == BoundaryEvidence::ProviderBoundary; }
    bool operator==(const BoundaryMark&) const = default;
};

// Sorts and merges half-open intervals; touching intervals [a,b) [b,c) become [a,c).
inline std::vector<CoverageInterval> mergeCoverageIntervals(std::vector<CoverageInterval> intervals) {
    std::vector<CoverageInterval> valid;
    valid.reserve(intervals.size());
    for (const auto& interval : intervals)
        if (!interval.empty()) valid.push_back(interval);
    std::sort(valid.begin(), valid.end(), [](const CoverageInterval& a, const CoverageInterval& b) {
        if (a.begin != b.begin) return a.begin < b.begin;
        return a.end < b.end;
    });
    std::vector<CoverageInterval> merged;
    for (const auto& interval : valid) {
        if (merged.empty() || interval.begin > merged.back().end) {
            merged.push_back(interval);
        } else {
            merged.back().end = std::max(merged.back().end, interval.end);
        }
    }
    return merged;
}

// ---------------------------------------------------------------------------------------------
// Per-pane / per-segment coverage
// ---------------------------------------------------------------------------------------------

// Tracks one contiguous document/segment coordinate space. Verified intervals are successfully
// processed content; unread records explicit gaps and unresolved OCR failures; observed extent is
// the bounding span ever sampled (which may contain gaps); verified extent is the bounding span of
// processed intervals. Upward and downward visited interval sets stay separate around the start.
class SegmentCoverage {
    Id segment_{};
    std::vector<CoverageInterval> verified_;
    std::vector<UnreadRegion> unread_;
    std::optional<CoverageInterval> observed_;
    BoundaryMark top_, bottom_;
    std::optional<std::int64_t> start_;
    std::vector<CoverageInterval> visitedDown_, visitedUp_;

    static void normalizeUnread(std::vector<UnreadRegion>& list) {
        std::sort(list.begin(), list.end(), [](const UnreadRegion& a, const UnreadRegion& b) {
            if (a.begin != b.begin) return a.begin < b.begin;
            if (a.end != b.end) return a.end < b.end;
            return a.recognitionFailure < b.recognitionFailure;
        });
        std::vector<UnreadRegion> merged;
        for (const auto& region : list) {
            if (region.end <= region.begin) continue;
            if (!merged.empty() && merged.back().recognitionFailure == region.recognitionFailure &&
                region.begin <= merged.back().end) {
                merged.back().end = std::max(merged.back().end, region.end);
                if (merged.back().reason.empty()) merged.back().reason = region.reason;
            } else {
                merged.push_back(region);
            }
        }
        list = std::move(merged);
    }

    void pruneCoveredUnread() {
        std::vector<UnreadRegion> kept;
        kept.reserve(unread_.size());
        for (const auto& region : unread_)
            if (!isCovered(region.begin, region.end)) kept.push_back(region);
        unread_ = std::move(kept);
    }
public:
    SegmentCoverage() = default;
    explicit SegmentCoverage(Id segment) : segment_(segment) {}

    Id segment() const { return segment_; }

    // ---- observed vs processed extents ----
    void addObserved(std::int64_t begin, std::int64_t end) {
        if (end <= begin) return;
        if (!observed_) observed_ = CoverageInterval{begin, end};
        else {
            observed_->begin = std::min(observed_->begin, begin);
            observed_->end = std::max(observed_->end, end);
        }
    }
    const std::optional<CoverageInterval>& observedExtent() const { return observed_; }
    std::optional<CoverageInterval> verifiedExtent() const {
        if (verified_.empty()) return std::nullopt;
        return CoverageInterval{verified_.front().begin, verified_.back().end};
    }

    // ---- verified intervals ----
    // Adds a successfully processed strip. Also counts as observed and resolves fully covered
    // unread gaps or recognition failures.
    void addVerified(std::int64_t begin, std::int64_t end) {
        if (end <= begin) return;
        verified_.push_back({begin, end});
        verified_ = mergeCoverageIntervals(std::move(verified_));
        addObserved(begin, end);
        pruneCoveredUnread();
    }
    const std::vector<CoverageInterval>& verifiedIntervals() const { return verified_; }
    bool isCovered(std::int64_t begin, std::int64_t end) const {
        if (end <= begin) return true;
        for (const auto& interval : verified_) {
            if (interval.begin > begin) break;
            if (interval.begin <= begin && interval.end >= end) return true;
        }
        return false;
    }
    bool isCoveredAt(std::int64_t coordinate) const {
        for (const auto& interval : verified_) {
            if (coordinate < interval.begin) break;
            if (coordinate >= interval.begin && coordinate < interval.end) return true;
        }
        return false;
    }
    // Complement of verified intervals inside [begin, end), in sorted order.
    std::vector<CoverageInterval> uncoveredWithin(std::int64_t begin, std::int64_t end) const {
        std::vector<CoverageInterval> holes;
        if (end <= begin) return holes;
        std::int64_t cursor = begin;
        for (const auto& interval : verified_) {
            if (interval.end <= cursor) continue;
            if (interval.begin >= end) break;
            if (interval.begin > cursor) holes.push_back({cursor, std::min(interval.begin, end)});
            cursor = std::max(cursor, interval.end);
            if (cursor >= end) break;
        }
        if (cursor < end) holes.push_back({cursor, end});
        return holes;
    }

    // ---- unread gaps and recognition failures ----
    void markUnread(std::int64_t begin, std::int64_t end, bool recognitionFailure, std::wstring reason) {
        if (end <= begin) return;
        unread_.push_back({begin, end, recognitionFailure, std::move(reason)});
        normalizeUnread(unread_);
    }
    void markGap(std::int64_t begin, std::int64_t end,
                 std::wstring reason = L"unread gap") {
        markUnread(begin, end, false, std::move(reason));
    }
    void addRecognitionFailure(std::int64_t begin, std::int64_t end,
                               std::wstring reason = L"OCR failed") {
        if (end <= begin) return;
        addObserved(begin, end);
        markUnread(begin, end, true, std::move(reason));
    }
    const std::vector<UnreadRegion>& unread() const { return unread_; }
    std::vector<CoverageInterval> explicitGaps() const {
        std::vector<CoverageInterval> gaps;
        for (const auto& region : unread_)
            if (!region.recognitionFailure) gaps.push_back({region.begin, region.end});
        return gaps;
    }
    std::vector<CoverageInterval> recognitionFailureRegions() const {
        std::vector<CoverageInterval> regions;
        for (const auto& region : unread_)
            if (region.recognitionFailure) regions.push_back({region.begin, region.end});
        return regions;
    }
    std::size_t recognitionFailureCount() const {
        std::size_t count = 0;
        for (const auto& region : unread_) if (region.recognitionFailure) ++count;
        return count;
    }
    bool hasUnread() const { return !unread_.empty(); }

    // ---- boundary evidence ----
    void markBoundary(CoverageSide side, BoundaryEvidence evidence, std::int64_t position) {
        (side == CoverageSide::Top ? top_ : bottom_) = BoundaryMark{evidence, position};
    }
    void markProviderBoundary(CoverageSide side, std::int64_t position) {
        markBoundary(side, BoundaryEvidence::ProviderBoundary, position);
    }
    void markNoFurtherMovement(CoverageSide side, std::int64_t position) {
        markBoundary(side, BoundaryEvidence::NoFurtherMovement, position);
    }
    const BoundaryMark& topEvidence() const { return top_; }
    const BoundaryMark& bottomEvidence() const { return bottom_; }

    // Stable provider boundary on both ends, every region processed, and verified coverage spans
    // from the top boundary to the bottom boundary. Stationary evidence never satisfies this.
    bool isComplete() const {
        if (!top_.provider() || !bottom_.provider()) return false;
        if (top_.position > bottom_.position) return false;
        if (!unread_.empty()) return false;
        return isCovered(top_.position, bottom_.position);
    }

    // ---- start point and per-side visited intervals ----
    void setStart(std::int64_t start) { start_ = start; }
    std::optional<std::int64_t> start() const { return start_; }

    void addVisited(SearchDirection side, std::int64_t begin, std::int64_t end) {
        if (end <= begin) return;
        std::vector<CoverageInterval>& list = side == SearchDirection::Down ? visitedDown_ : visitedUp_;
        list.push_back({begin, end});
        list = mergeCoverageIntervals(std::move(list));
    }
    const std::vector<CoverageInterval>& visited(SearchDirection side) const {
        return side == SearchDirection::Down ? visitedDown_ : visitedUp_;
    }
    // Convenience: record both verified coverage and side-visited intervals for a strip.
    void recordStrip(SearchDirection side, std::int64_t begin, std::int64_t end) {
        addVerified(begin, end);
        addVisited(side, begin, end);
    }

    // True when the provider boundary on this side has been reached (and lies on that side of the
    // start point when one is known). A downward scan from the middle leaves the upward side open.
    bool sideReachedBoundary(SearchDirection side) const {
        if (side == SearchDirection::Down) {
            if (!bottom_.provider()) return false;
            return !start_ || bottom_.position >= *start_;
        }
        if (!top_.provider()) return false;
        return !start_ || top_.position <= *start_;
    }
    std::vector<SearchDirection> openDirections() const {
        std::vector<SearchDirection> open;
        if (!sideReachedBoundary(SearchDirection::Down)) open.push_back(SearchDirection::Down);
        if (!sideReachedBoundary(SearchDirection::Up)) open.push_back(SearchDirection::Up);
        return open;
    }
    // Find All: keep exploring `preferred` until its boundary is reached, then return the other
    // open side; nullopt when both provider boundaries are reached.
    std::optional<SearchDirection> nextOpenDirection(SearchDirection preferred) const {
        if (!sideReachedBoundary(preferred)) return preferred;
        const SearchDirection other = preferred == SearchDirection::Down ? SearchDirection::Up
                                                                         : SearchDirection::Down;
        if (!sideReachedBoundary(other)) return other;
        return std::nullopt;
    }
};

// Per-pane / per-segment coverage lookup; segments stay in deterministic insertion order.
class CoverageBook {
    std::vector<SegmentCoverage> segments_;
public:
    SegmentCoverage& segment(Id id) {
        for (auto& coverage : segments_)
            if (coverage.segment() == id) return coverage;
        segments_.emplace_back(id);
        return segments_.back();
    }
    const SegmentCoverage* find(Id id) const {
        for (const auto& coverage : segments_)
            if (coverage.segment() == id) return &coverage;
        return nullptr;
    }
    const std::vector<SegmentCoverage>& segments() const { return segments_; }
};

// ---------------------------------------------------------------------------------------------
// Stopping conditions from the plan table
// ---------------------------------------------------------------------------------------------

enum class EvidenceKind {
    None,
    StableProviderBoundary,  // stable provider boundary + no remaining gaps -> complete
    UnchangedFrame,          // same frame after a wheel request -> input ignored; recheck target
    LoadingOrGrowingExtent,  // loading indicator or growing extent -> wait, then re-evaluate
    LargeJumpNoOverlap,      // no overlap -> unknown middle interval; new segment / offer to fill
    EndlessOrTimeBudget,     // open-ended / budget expired -> show count and Resume
    OcrFailureStrip,         // OCR failed on a strip -> retry once, then mark partial
};

struct StopEvaluation {
    EvidenceKind evidence{EvidenceKind::None};
    StopReason reason{StopReason::Searching};
    bool stop{};
    bool complete{};
    bool partial{};
    bool wait{};
    bool resumable{};
    bool retryEligible{};
    std::wstring message;
};

// Maps one table evidence entry to an explicit stopping decision. `stationaryCount` compared to
// `stationaryThreshold` decides when repeated unchanged frames justify stopping (NoMovement).
// `ocrRetryUsed` suppresses the one allowed full-width OCR retry and marks the result partial.
inline StopEvaluation evaluateEvidence(EvidenceKind evidence, const SegmentCoverage& coverage,
                                       std::size_t stationaryCount = 0,
                                       std::size_t stationaryThreshold = 2,
                                       bool ocrRetryUsed = false) {
    StopEvaluation result;
    result.evidence = evidence;
    switch (evidence) {
    case EvidenceKind::None:
        result.reason = StopReason::Searching;
        break;
    case EvidenceKind::StableProviderBoundary: {
        result.complete = coverage.isComplete();
        result.stop = true;
        result.partial = !result.complete;
        result.resumable = !result.complete;
        result.reason = result.complete ? StopReason::Complete : StopReason::BoundaryReached;
        result.message = result.complete ? L"Traversal complete for provider scope"
                                         : L"Provider boundary reached with remaining gaps";
        break;
    }
    case EvidenceKind::UnchangedFrame:
        result.partial = true;
        result.resumable = true;
        if (stationaryThreshold > 0 && stationaryCount >= stationaryThreshold) {
            result.stop = true;
            result.reason = StopReason::NoMovement;
            result.message = L"No further movement detected";
        } else {
            result.reason = StopReason::Searching;
            result.message = L"Movement may have been ignored; recheck target and movement support";
        }
        break;
    case EvidenceKind::LoadingOrGrowingExtent:
        result.wait = true;
        result.partial = true;
        result.resumable = true;
        result.reason = StopReason::Searching;
        result.message = L"Content may still arrive; wait within a bounded budget and re-evaluate";
        break;
    case EvidenceKind::LargeJumpNoOverlap:
        result.partial = true;
        result.resumable = true;
        result.reason = StopReason::Searching;
        result.message = L"Unknown middle interval; new segment started; fill gap offered";
        break;
    case EvidenceKind::EndlessOrTimeBudget:
        result.stop = true;
        result.partial = true;
        result.resumable = true;
        result.reason = StopReason::TimeBudget;
        result.message = L"Open-ended search; show discovered count and Resume";
        break;
    case EvidenceKind::OcrFailureStrip:
        result.partial = true;
        result.resumable = true;
        result.complete = false;
        result.reason = StopReason::OcrFailure;
        result.retryEligible = !ocrRetryUsed;
        result.stop = ocrRetryUsed;
        result.message = ocrRetryUsed ? L"OCR failed; unread region marked partial"
                                      : L"OCR failed; retry once at full width";
        break;
    }
    return result;
}

// Convenience conversion of coverage for progressive display. Stop reason reflects completion or
// unresolved recognition failures; callers may override it with a scan-level stop reason.
inline ProgressSnapshot coverageSnapshot(const SegmentCoverage& coverage,
                                         SearchDirection direction = SearchDirection::Down) {
    ProgressSnapshot snapshot;
    snapshot.direction = direction;
    snapshot.coverage = coverage.verifiedIntervals();
    snapshot.unread = coverage.unread();
    snapshot.recognitionFailures = coverage.recognitionFailureCount();
    if (coverage.isComplete()) snapshot.stop = StopReason::Complete;
    else if (coverage.recognitionFailureCount() > 0) snapshot.stop = StopReason::OcrFailure;
    else snapshot.stop = StopReason::Searching;
    return snapshot;
}

}  // namespace vf
