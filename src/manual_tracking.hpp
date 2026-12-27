#pragma once
#include "alignment.hpp"
#include "coverage.hpp"
#include "document.hpp"
#include "scan_controller.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Manual-scroll samples fed into the same alignment code as automatic traversal (PLANS.md 19)
// ---------------------------------------------------------------------------------------------

struct ObservedLine {
    std::wstring text;
    int yInPane{};   // local to the moving pane area
    int height{};
};

// One accepted capture of the target pane. `manual` distinguishes a user scroll/drag sample
// from the result of a scanner movement request. `telemetryOffset` is optional scrollbar/drag
// position, used only when visual overlap cannot be established.
struct ScrollSample {
    Id pane{};
    FrameBuffer frame{};
    PanelArea area{};
    std::optional<std::int64_t> telemetryOffset{};
    std::vector<ObservedLine> lines{};
    bool manual{true};
};

enum class ManualSampleResult {
    Accepted,
    AcceptedWithGap,
    UnpositionedNoOverlap,
    IgnoredOtherPane,
    RejectedPane,
    RejectedDirection,
    UnexpectedSample,
    NoPending,
    InvalidInput,
};

struct TrackedLine {
    Id blockId{}, revision{};
    std::wstring text;
    std::int64_t documentTop{}, documentBottom{};
    bool operator==(const TrackedLine&) const = default;
};

struct LineMatch {
    Hit hit;
    std::wstring text;
    std::int64_t documentTop{}, documentBottom{};
};

namespace manual_tracking_detail {
struct OwnedFrame {
    std::vector<unsigned char> pixels;
    int width{}, height{};
    bool valid() const { return !pixels.empty() && width > 0 && height > 0; }
    FrameBuffer view() const {
        return FrameBuffer{pixels.empty() ? nullptr : pixels.data(), width, height, width * 4};
    }
};

inline bool copyFrame(const FrameBuffer& source, OwnedFrame& out) {
    if (!source.pixels || source.width <= 0 || source.height <= 0) return false;
    const int stride = source.stride > 0 ? source.stride : source.width * 4;
    if (stride < source.width * 4) return false;
    out.width = source.width;
    out.height = source.height;
    out.pixels.resize(static_cast<std::size_t>(source.width) * source.height * 4);
    for (int y = 0; y < source.height; ++y) {
        const unsigned char* row = source.pixels + static_cast<std::size_t>(y) * stride;
        std::copy(row, row + static_cast<std::size_t>(source.width) * 4,
                  out.pixels.begin() + static_cast<std::size_t>(y) * source.width * 4);
    }
    return true;
}

inline PanelArea effectiveArea(const PanelArea& area, const FrameBuffer& frame) {
    if (area.width > 0 && area.height > 0) return area;
    return PanelArea{0, 0, frame.width, frame.height};
}

inline bool validArea(const PanelArea& area, int frameWidth, int frameHeight) {
    return area.width > 0 && area.height > 0 && area.x >= 0 && area.y >= 0 &&
           area.x + area.width <= frameWidth && area.y + area.height <= frameHeight;
}

}  // namespace manual_tracking_detail

// Feeds accepted manual-scroll samples through alignment.hpp, keeps the debounce burst path to
// one last-accepted anchor plus one newest pending frame, records gaps when overlap cannot be
// established, cancels automatic movement on target-pane manual motion first, checks automatic
// movement expectations against observed pane/direction, and ignores unrelated-pane wheel input.
class ManualScrollTracker {
    using OwnedFrame = manual_tracking_detail::OwnedFrame;

    struct PendingSample {
        bool valid{};
        ScrollSample sample{};
        OwnedFrame owned;
        std::uint64_t sequence{};
    };
    struct ExpectedMove {
        bool active{};
        Id pane{};
        SearchDirection direction{SearchDirection::Down};
        int step{};
        std::uint64_t id{};
    };

    Id pane_{};
    AlignmentOptions alignmentOptions_{};
    SegmentCoverage coverage_{};
    OwnedFrame anchorOwned_;
    PanelArea anchorArea_{};
    bool hasAnchor_{};
    std::int64_t offset_{};
    PendingSample pending_;
    ExpectedMove expected_{};
    ScanController* controller_{};

    std::vector<Block> blocks_;
    std::vector<TrackedLine> lines_;
    DocumentIndex index_;
    Id nextBlockId_{1};
    Id nextRevision_{1};

    std::uint64_t gaps_{};
    std::uint64_t dropped_{};
    std::uint64_t ignoredOtherPane_{};
    std::uint64_t cancelledAutomatic_{};
    std::uint64_t rejectedMoves_{};
    std::uint64_t overlapFailures_{};
    std::uint64_t nextExpectedId_{};
    bool requiresReacquisition_{};
    bool manualMotionSeen_{};

    void indexLines(const std::vector<ObservedLine>& observed, std::int64_t sampleOffset) {
        bool added = false;
        for (const auto& line : observed) {
            if (line.text.empty()) continue;
            Block block = makeBlock(nextBlockId_++, pane_, ++nextRevision_, line.text);
            const std::int64_t top = sampleOffset + line.yInPane;
            const std::int64_t bottom = top + (line.height > 0 ? line.height : 16);
            lines_.push_back(TrackedLine{block.id, block.revision, line.text, top, bottom});
            blocks_.push_back(std::move(block));
            added = true;
        }
        if (added) index_ = DocumentIndex(blocks_);
    }

    void adoptAnchor(const OwnedFrame& owned, const PanelArea& area, std::int64_t newOffset) {
        anchorOwned_ = owned;
        anchorArea_ = area;
        hasAnchor_ = true;
        offset_ = newOffset;
    }

    void acceptOwned(const PendingSample& sample, const PanelArea& area, std::int64_t newOffset) {
        adoptAnchor(sample.owned, area, newOffset);
        coverage_.addVerified(newOffset, newOffset + area.height);
        indexLines(sample.sample.lines, newOffset);
    }

    ManualSampleResult acceptTelemetryOnly(PendingSample& sample, const PanelArea& area,
                                           std::int64_t newOffset) {
        acceptOwned(sample, area, newOffset);
        return ManualSampleResult::Accepted;
    }

    void applyOverlapFailure(const PendingSample& sample, const PanelArea& area) {
        ++overlapFailures_;
        if (!sample.sample.telemetryOffset.has_value()) {
            requiresReacquisition_ = true;
            return;
        }
        const std::int64_t newOffset = *sample.sample.telemetryOffset;
        const std::int64_t oldBegin = offset_;
        const std::int64_t oldEnd = offset_ + area.height;
        const std::int64_t newBegin = newOffset;
        const std::int64_t newEnd = newOffset + area.height;
        bool recordGap = false;
        std::int64_t gapBegin = 0, gapEnd = 0;
        if (newBegin > oldEnd) {
            gapBegin = oldEnd;
            gapEnd = newBegin;
            recordGap = true;
        } else if (newEnd < oldBegin) {
            gapBegin = newEnd;
            gapEnd = oldBegin;
            recordGap = true;
        } else if (newEnd > oldBegin && newBegin < oldEnd) {
            // Numeric offsets overlap but the pixels do not agree: the overlap region itself is
            // unverified, so record it as a gap instead of inventing a contiguous join.
            gapBegin = std::max(oldBegin, newBegin);
            gapEnd = std::min(oldEnd, newEnd);
            recordGap = gapEnd > gapBegin;
        }
        if (recordGap) {
            coverage_.markGap(gapBegin, gapEnd,
                              L"large jump with no overlap; unknown middle interval");
            ++gaps_;
        }
    }

public:
    ManualScrollTracker() = default;

    void setPane(Id pane) {
        pane_ = pane;
        coverage_ = SegmentCoverage(pane);
    }
    Id pane() const { return pane_; }
    void setAlignmentOptions(const AlignmentOptions& options) { alignmentOptions_ = options; }
    const AlignmentOptions& alignmentOptions() const { return alignmentOptions_; }
    void attachController(ScanController* controller) { controller_ = controller; }
    ScanController* controller() const { return controller_; }

    // The scanner records what it is about to move: pane, direction and step. A submitted
    // automatic sample must agree with pane and direction before anything is indexed.
    std::uint64_t expectAutomaticMove(Id pane, SearchDirection direction, int step) {
        expected_ = ExpectedMove{true, pane, direction, step, ++nextExpectedId_};
        return expected_.id;
    }
    void clearExpectedMove() { expected_.active = false; }
    bool expectedMoveActive() const { return expected_.active; }

    // Establish the first accepted anchor sample with a known document offset.
    ManualSampleResult begin(const ScrollSample& sample, std::int64_t documentOffset) {
        if (sample.pane != pane_) {
            ++ignoredOtherPane_;
            return ManualSampleResult::IgnoredOtherPane;
        }
        OwnedFrame owned;
        if (!manual_tracking_detail::copyFrame(sample.frame, owned))
            return ManualSampleResult::InvalidInput;
        PanelArea area = manual_tracking_detail::effectiveArea(sample.area, sample.frame);
        if (!manual_tracking_detail::validArea(area, sample.frame.width, sample.frame.height))
            return ManualSampleResult::InvalidInput;
        adoptAnchor(owned, area, documentOffset);
        coverage_.addVerified(documentOffset, documentOffset + area.height);
        indexLines(sample.lines, documentOffset);
        return ManualSampleResult::Accepted;
    }

    // Result of a movement the scanner requested. Must agree with the expected pane/direction.
    ManualSampleResult submitAutomaticSample(const ScrollSample& sample) {
        if (!expected_.active) return ManualSampleResult::UnexpectedSample;
        if (sample.pane != pane_ || sample.pane != expected_.pane) {
            ++rejectedMoves_;
            expected_.active = false;
            requiresReacquisition_ = true;
            return ManualSampleResult::RejectedPane;
        }
        if (!hasAnchor_) {
            expected_.active = false;
            return ManualSampleResult::InvalidInput;
        }
        OwnedFrame owned;
        if (!manual_tracking_detail::copyFrame(sample.frame, owned)) {
            expected_.active = false;
            return ManualSampleResult::InvalidInput;
        }
        const PanelArea area = anchorArea_;
        if (!manual_tracking_detail::validArea(area, owned.width, owned.height)) {
            expected_.active = false;
            return ManualSampleResult::InvalidInput;
        }
        const AlignmentResult result = alignFrames(anchorOwned_.view(), owned.view(), area,
                                                   alignmentOptions_);
        if (!result.confident) {
            ++overlapFailures_;
            expected_.active = false;
            requiresReacquisition_ = true;
            return ManualSampleResult::UnpositionedNoOverlap;
        }
        const bool agrees = (expected_.direction == SearchDirection::Down && result.dy > 0) ||
                            (expected_.direction == SearchDirection::Up && result.dy < 0);
        if (!agrees) {
            ++rejectedMoves_;
            expected_.active = false;
            requiresReacquisition_ = true;
            return ManualSampleResult::RejectedDirection;
        }
        PendingSample accepted;
        accepted.valid = true;
        accepted.sample = sample;
        accepted.owned = std::move(owned);
        expected_.active = false;
        acceptOwned(accepted, area, offset_ + result.dy);
        return ManualSampleResult::Accepted;
    }

    // Debounce burst path: only the newest pending sample is retained next to the last accepted
    // anchor frame; intermediate samples are dropped. Manual motion on the target pane cancels
    // any expected automatic movement first. Events on other panes are ignored completely.
    bool queueManualSample(const ScrollSample& sample, std::uint64_t sequence = 0) {
        if (sample.pane != pane_) {
            ++ignoredOtherPane_;
            return false;
        }
        if (expected_.active) {
            expected_.active = false;
            ++cancelledAutomatic_;
            requiresReacquisition_ = true;
            if (controller_) controller_->onManualEvent(ManualEvent{pane_, true, true});
        }
        OwnedFrame owned;
        if (!manual_tracking_detail::copyFrame(sample.frame, owned)) return false;
        const PanelArea area = manual_tracking_detail::effectiveArea(sample.area, sample.frame);
        if (!manual_tracking_detail::validArea(area, sample.frame.width, sample.frame.height))
            return false;
        if (pending_.valid) ++dropped_;
        pending_ = PendingSample{};
        pending_.valid = true;
        pending_.sample = sample;
        pending_.sample.frame = owned.view();
        pending_.owned = std::move(owned);
        pending_.sequence = sequence;
        manualMotionSeen_ = true;
        return true;
    }

    bool hasPending() const { return pending_.valid; }
    void dropPending() {
        if (pending_.valid) {
            pending_.valid = false;
            pending_ = PendingSample{};
        }
    }

    // Align the retained anchor frame against the newest pending frame. Confident overlap is
    // accepted through alignment.hpp; otherwise telemetry (when present) positions a new anchor
    // and the unknown interval is recorded as a gap.
    ManualSampleResult flushPending() {
        if (!pending_.valid) return ManualSampleResult::NoPending;
        PendingSample current = std::move(pending_);
        pending_ = PendingSample{};
        const PanelArea sampleArea =
            manual_tracking_detail::effectiveArea(current.sample.area, current.owned.view());
        if (!manual_tracking_detail::validArea(sampleArea, current.owned.width,
                                               current.owned.height))
            return ManualSampleResult::InvalidInput;
        if (!hasAnchor_) {
            if (!current.sample.telemetryOffset.has_value())
                return ManualSampleResult::UnpositionedNoOverlap;
            return acceptTelemetryOnly(current, sampleArea, *current.sample.telemetryOffset);
        }
        const AlignmentResult result = alignFrames(anchorOwned_.view(), current.owned.view(),
                                                   anchorArea_, alignmentOptions_);
        if (result.confident) {
            acceptOwned(current, anchorArea_, offset_ + result.dy);
            return ManualSampleResult::Accepted;
        }
        applyOverlapFailure(current, anchorArea_);
        if (!current.sample.telemetryOffset.has_value())
            return ManualSampleResult::UnpositionedNoOverlap;
        acceptOwned(current, anchorArea_, *current.sample.telemetryOffset);
        return ManualSampleResult::AcceptedWithGap;
    }

    // ---- inspection ----
    bool hasAnchor() const { return hasAnchor_; }
    std::int64_t offset() const { return offset_; }
    const PanelArea& anchorArea() const { return anchorArea_; }
    const SegmentCoverage& coverage() const { return coverage_; }
    const std::vector<TrackedLine>& lines() const { return lines_; }
    std::uint64_t gapsRecorded() const { return gaps_; }
    std::uint64_t droppedSamples() const { return dropped_; }
    std::uint64_t ignoredOtherPaneCount() const { return ignoredOtherPane_; }
    std::uint64_t cancelledAutomaticMoveCount() const { return cancelledAutomatic_; }
    std::uint64_t rejectedMoveCount() const { return rejectedMoves_; }
    std::uint64_t overlapFailureCount() const { return overlapFailures_; }
    bool requiresReacquisition() const { return requiresReacquisition_; }
    bool manualMotionSeen() const { return manualMotionSeen_; }

    std::vector<LineMatch> find(const std::wstring& query) const {
        std::vector<LineMatch> matches;
        const std::vector<Hit> hits = index_.find(query);
        for (const auto& hit : hits) {
            for (const auto& line : lines_) {
                if (line.blockId != hit.block) continue;
                matches.push_back(LineMatch{hit, line.text, line.documentTop, line.documentBottom});
                break;
            }
        }
        return matches;
    }
};

}  // namespace vf
