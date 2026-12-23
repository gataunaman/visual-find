#pragma once
#include "coverage.hpp"
#include "document.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

enum class ScanMode { FindNext, FindAll };

enum class ScanState {
    Prepare,
    Observe,
    Advance,
    Settle,
    Align,
    Index,
    Recover,
    Reveal,
    Paused,
    Finished,
    Unsupported,
};

enum class ScanStopReason {
    None,
    Found,               // Find Next verified the nearest eligible hit
    Complete,            // both provider boundaries, no gaps or recognition failures
    BoundaryReached,     // one boundary reached, opposite side still unsearched
    NoMovement,          // stationary captures; document end not proven
    TimeBudget,          // endless/time budget; resumable and explicitly incomplete
    OcrFailure,          // unread recognition failure region; partial
    UserStopped,         // explicit Stop command
    ManualInterference,  // manual motion on the target cancelled automatic movement
    ParentMotion,        // unexpected parent motion; child retained for reacquisition
    TargetLost,          // foreground/pointer/target gate mismatch
    Unsupported,         // Prepare validation failed
    AmbiguousOverlap,    // alignment uncertain
    Overshoot,           // movement exceeded the bounded target
    LoadingWaitExpired,  // loading/extent growth did not settle in budget
};

enum class MoveKind { Step, AnchorJump };

struct ScanConfig {
    int paneHeight{800};             // usable pane height in pixels
    double stepFraction{0.6};        // first desired step = 60% of usable height
    int minStep{80};
    int maxStep{0};                  // 0 means paneHeight
    int recoverStepDivisor{2};
    int maxRecoveries{2};
    std::size_t stationaryLimit{2};  // repeated unchanged frames -> NoMovement
    std::size_t loadingWaitLimit{3};
};

// Foreground target and pointer destination must both match the target pane before movement.
struct TargetGate {
    bool targetValid{};
    bool foreground{};
    bool pointerMatches{};
    bool scrollSupported{true};
    Id pane{};
    bool ready(Id targetPane) const {
        return targetValid && foreground && pointerMatches && scrollSupported && pane == targetPane;
    }
};

// One explicit bounded movement. Only one request is ever outstanding; a result must quote its id.
struct MovementRequest {
    std::uint64_t id{};
    Id pane{};
    SearchDirection direction{SearchDirection::Down};
    MoveKind kind{MoveKind::Step};
    int step{};                    // desired displacement magnitude for Step
    std::int64_t targetOffset{};   // document offset for AnchorJump
    bool wheelFallback{};          // false = direct panel scroll
    bool operator==(const MovementRequest&) const = default;
};

struct ObservedHit {
    Hit hit{};
    std::int64_t top{};            // document vertical position (reading-order key)
    std::int64_t bottom{};
    bool eligible{true};
    bool operator==(const ObservedHit&) const = default;
};

struct RecognitionFailure {
    std::int64_t begin{}, end{};
    std::wstring reason;
    bool operator==(const RecognitionFailure&) const = default;
};

// One fresh stable observation of the visible pane in document coordinates.
struct StableSample {
    std::int64_t visibleBegin{};
    std::int64_t visibleEnd{};
    std::vector<ObservedHit> hits;
    bool stable{true};
    std::optional<std::int64_t> providerTopBoundary{};
    std::optional<std::int64_t> providerBottomBoundary{};
    std::optional<RecognitionFailure> recognitionFailure{};
    bool operator==(const StableSample&) const = default;
};

// Result of one movement request. `displacement` is the signed increase in document offset
// (positive = downward/forward). Unchanged/ignored input is reported with unchanged=true.
struct MoveResult {
    std::uint64_t requestId{};
    bool moved{};
    std::int64_t displacement{};
    bool unchanged{};
    bool stableSample{};
    bool parentMovedUnexpectedly{};
    bool loading{};
    bool operator==(const MoveResult&) const = default;
};

// Alignment estimate for the settled movement.
struct Alignment {
    bool reliable{true};
    bool hasOverlap{true};
    bool ambiguous{false};
    bool overshoot{false};
    std::int64_t displacement{};
    bool operator==(const Alignment&) const = default;
};

struct ManualEvent {
    Id pane{};
    bool wheelInput{true};
    bool moved{};
    bool operator==(const ManualEvent&) const = default;
};

// Deterministic state machine for search-driven traversal of one raster pane. It owns no Win32 or
// OCR objects: callers supply observations, movement results, alignment estimates and events.
class ScanController {
    Id pane_{};
    ScanConfig config_{};
    ScanMode mode_{ScanMode::FindNext};
    SearchDirection direction_{SearchDirection::Down};
    TargetGate gate_{};
    bool wheelFallback_{false};
    ScanState state_{ScanState::Prepare};
    std::uint64_t nextRequestId_{};
    std::optional<MovementRequest> pending_{};
    std::uint64_t lastInvalidatedRequest_{};
    std::uint64_t invalidatedRequests_{};
    std::uint64_t blockedRequests_{};
    std::uint64_t ignoredManualEvents_{};
    std::uint64_t directionReversals_{};
    std::uint64_t gapsRecorded_{};
    std::uint64_t resumeCount_{};
    std::int64_t anchorOffset_{};
    std::int64_t offset_{};
    std::int64_t cursorY_{};
    SegmentCoverage coverage_;
    std::vector<ObservedHit> hits_;
    std::optional<ObservedHit> selectedHit_;
    std::optional<ObservedHit> candidate_;
    std::vector<Hit> revealed_;
    std::optional<StableSample> pendingSample_;
    std::int64_t pendingMoveDisplacement_{};
    Alignment pendingAlignment_{};
    MoveKind lastRequestKind_{MoveKind::Step};
    int desiredStep_{};
    int lastRequestedStep_{};
    std::size_t stationaryCount_{};
    std::size_t recoveriesUsed_{};
    std::size_t loadingWaits_{};
    bool observedBoundsValid_{};
    std::int64_t minVisibleBegin_{};
    std::int64_t maxVisibleEnd_{};
    bool requiresReacquisition_{};
    bool returnPending_{};
    bool cancelledByManual_{};
    ScanStopReason stopReason_{ScanStopReason::None};
    ScanStopReason recoverReason_{ScanStopReason::AmbiguousOverlap};
    bool complete_{};
    bool partial_{};
    bool resumable_{};
    std::wstring message_;

    int maxStepValue() const {
        return std::max(config_.maxStep > 0 ? config_.maxStep : config_.paneHeight, 1);
    }
    int minStepValue() const {
        return std::min(std::max(config_.minStep, 1), maxStepValue());
    }
    int initialStep() const {
        const double raw = double(std::max(config_.paneHeight, 1)) * config_.stepFraction;
        return std::clamp(static_cast<int>(std::lround(raw)), minStepValue(), maxStepValue());
    }
    bool gateReady() const { return gate_.ready(pane_); }

    static bool hitTieLess(const ObservedHit& a, const ObservedHit& b) {
        if (a.hit.block != b.hit.block) return a.hit.block < b.hit.block;
        if (a.hit.begin != b.hit.begin) return a.hit.begin < b.hit.begin;
        if (a.hit.end != b.hit.end) return a.hit.end < b.hit.end;
        return a.hit.revision < b.hit.revision;
    }
    bool isRevealed(const Hit& hit) const {
        for (const auto& revealed : revealed_) if (revealed == hit) return true;
        return false;
    }
    void addDiscoveredHit(const ObservedHit& observed) {
        for (auto& existing : hits_) {
            if (existing.hit == observed.hit) {
                existing.eligible = existing.eligible || observed.eligible;
                if (observed.top < existing.top) {
                    existing.top = observed.top;
                    existing.bottom = observed.bottom;
                }
                return;
            }
        }
        hits_.push_back(observed);
        std::sort(hits_.begin(), hits_.end(), [](const ObservedHit& a, const ObservedHit& b) {
            if (a.top != b.top) return a.top < b.top;
            return hitTieLess(a, b);
        });
    }
    std::optional<ObservedHit> nearestCandidate() const {
        std::optional<ObservedHit> best;
        const bool includeCurrent = mode_ == ScanMode::FindAll;
        for (const auto& hit : hits_) {
            if (!hit.eligible || isRevealed(hit.hit)) continue;
            const bool beyond = direction_ == SearchDirection::Down
                ? (includeCurrent ? hit.top >= cursorY_ : hit.top > cursorY_)
                : (includeCurrent ? hit.top <= cursorY_ : hit.top < cursorY_);
            if (!beyond) continue;
            if (!best) {
                best = hit;
                continue;
            }
            if (direction_ == SearchDirection::Down) {
                if (hit.top < best->top || (hit.top == best->top && hitTieLess(hit, *best))) best = hit;
            } else {
                if (hit.top > best->top || (hit.top == best->top && hitTieLess(hit, *best))) best = hit;
            }
        }
        return best;
    }

    void ingestSample(const StableSample& sample) {
        if (sample.visibleEnd > sample.visibleBegin) {
            if (observedBoundsValid_) {
                if (direction_ == SearchDirection::Down && sample.visibleBegin > maxVisibleEnd_) {
                    coverage_.markGap(maxVisibleEnd_, sample.visibleBegin,
                                      L"large jump with no overlap; unknown middle interval");
                    ++gapsRecorded_;
                } else if (direction_ == SearchDirection::Up && sample.visibleEnd < minVisibleBegin_) {
                    coverage_.markGap(sample.visibleEnd, minVisibleBegin_,
                                      L"large jump with no overlap; unknown middle interval");
                    ++gapsRecorded_;
                }
            }
            if (!observedBoundsValid_) {
                minVisibleBegin_ = sample.visibleBegin;
                maxVisibleEnd_ = sample.visibleEnd;
                observedBoundsValid_ = true;
            } else {
                minVisibleBegin_ = std::min(minVisibleBegin_, sample.visibleBegin);
                maxVisibleEnd_ = std::max(maxVisibleEnd_, sample.visibleEnd);
            }
            if (sample.recognitionFailure) {
                const std::int64_t failureBegin =
                    std::clamp(sample.recognitionFailure->begin, sample.visibleBegin, sample.visibleEnd);
                const std::int64_t failureEnd =
                    std::clamp(sample.recognitionFailure->end, sample.visibleBegin, sample.visibleEnd);
                coverage_.addObserved(sample.visibleBegin, sample.visibleEnd);
                if (failureBegin > sample.visibleBegin)
                    coverage_.addVerified(sample.visibleBegin, failureBegin);
                if (failureEnd < sample.visibleEnd)
                    coverage_.addVerified(failureEnd, sample.visibleEnd);
                if (failureEnd > failureBegin)
                    coverage_.addRecognitionFailure(
                        failureBegin, failureEnd,
                        sample.recognitionFailure->reason.empty() ? L"OCR failed"
                                                                  : sample.recognitionFailure->reason);
            } else {
                coverage_.addVerified(sample.visibleBegin, sample.visibleEnd);
            }
            coverage_.addVisited(direction_, sample.visibleBegin, sample.visibleEnd);
        }
        if (sample.providerTopBoundary)
            coverage_.markProviderBoundary(CoverageSide::Top, *sample.providerTopBoundary);
        if (sample.providerBottomBoundary)
            coverage_.markProviderBoundary(CoverageSide::Bottom, *sample.providerBottomBoundary);
        for (const auto& hit : sample.hits) addDiscoveredHit(hit);
    }

    void cancelPendingRequest() {
        if (pending_) {
            lastInvalidatedRequest_ = pending_->id;
            ++invalidatedRequests_;
            pending_.reset();
        }
        pendingSample_.reset();
        candidate_.reset();
        returnPending_ = false;
    }

    void finish(ScanStopReason reason, bool complete, bool partial, bool resumable,
                std::wstring message) {
        pending_.reset();
        pendingSample_.reset();
        candidate_.reset();
        returnPending_ = false;
        stopReason_ = reason;
        complete_ = complete;
        partial_ = partial;
        resumable_ = resumable;
        message_ = std::move(message);
        state_ = ScanState::Finished;
    }

    void enterRecover(ScanStopReason reason, std::wstring message) {
        pending_.reset();
        pendingSample_.reset();
        candidate_.reset();
        returnPending_ = false;
        state_ = ScanState::Recover;
        stopReason_ = reason;
        recoverReason_ = reason;
        message_ = std::move(message);
    }

    void finishAtBoundary() {
        if (coverage_.recognitionFailureCount() > 0) {
            finish(ScanStopReason::OcrFailure, false, true, true,
                   L"traversal ended with unread OCR failure region; partial result");
        } else if (direction_ == SearchDirection::Down) {
            finish(ScanStopReason::BoundaryReached, false, true, true,
                   L"bottom boundary reached; top unsearched");
        } else {
            finish(ScanStopReason::BoundaryReached, false, true, true,
                   L"top boundary reached; bottom unsearched");
        }
    }

    bool afterObserveDecision() {
        if (auto candidate = nearestCandidate()) {
            candidate_ = *candidate;
            state_ = ScanState::Reveal;
            stopReason_ = ScanStopReason::None;
            message_ = L"candidate hit verified; awaiting reveal confirmation";
            return true;
        }
        if (coverage_.sideReachedBoundary(direction_)) {
            if (mode_ == ScanMode::FindAll) {
                if (auto next = coverage_.nextOpenDirection(direction_)) {
                    if (*next != direction_) {
                        direction_ = *next;
                        returnPending_ = true;
                        message_ = L"Find All: boundary reached; return to start anchor for remaining side";
                    } else {
                        message_ = L"advancing toward boundary";
                    }
                    state_ = ScanState::Advance;
                    stopReason_ = ScanStopReason::None;
                    return true;
                }
                if (coverage_.isComplete()) {
                    finish(ScanStopReason::Complete, true, false, false, L"scan complete");
                } else if (coverage_.recognitionFailureCount() > 0) {
                    finish(ScanStopReason::OcrFailure, false, true, true,
                           L"traversal ended with unread OCR failure region; partial result");
                } else if (coverage_.hasUnread()) {
                    finish(ScanStopReason::BoundaryReached, false, true, true,
                           L"both boundaries reached but gaps remain unknown");
                } else {
                    finish(ScanStopReason::BoundaryReached, false, true, true,
                           L"both boundaries reached but coverage is incomplete");
                }
                return true;
            }
            finishAtBoundary();
            return true;
        }
        state_ = ScanState::Advance;
        stopReason_ = ScanStopReason::None;
        message_ = L"ready to request one bounded movement";
        return true;
    }

    static std::int64_t magnitude(std::int64_t value) {
        return value < 0 ? -value : value;
    }

    void adaptStep(std::int64_t displacement) {
        if (lastRequestKind_ != MoveKind::Step) return;
        const std::int64_t rawObserved = magnitude(displacement);
        if (rawObserved <= 0) return;
        const int observed = static_cast<int>(
            std::min<std::int64_t>(rawObserved, static_cast<std::int64_t>(maxStepValue()) * 4));
        if (observed > lastRequestedStep_) {
            const int excess = observed - lastRequestedStep_;
            desiredStep_ = std::clamp(std::max(minStepValue(), lastRequestedStep_ - excess),
                                      minStepValue(), maxStepValue());
        } else if (observed < lastRequestedStep_) {
            desiredStep_ = std::clamp(observed, minStepValue(), maxStepValue());
        }
    }
public:
    ScanController() = default;

    // ---- configuration and lifecycle ----
    void setConfig(const ScanConfig& config) { config_ = config; }
    const ScanConfig& config() const { return config_; }
    void setMode(ScanMode mode) { mode_ = mode; }
    ScanMode mode() const { return mode_; }
    void setWheelFallback(bool enabled) { wheelFallback_ = enabled; }
    bool wheelFallback() const { return wheelFallback_; }
    void updateGate(const TargetGate& gate) { gate_ = gate; }
    const TargetGate& gate() const { return gate_; }
    void setCursor(std::int64_t cursor) { cursorY_ = cursor; }

    // Prepare: validate target and save the starting anchor. Prepare -> Observe or Unsupported.
    bool prepare(Id pane, const TargetGate& gate, std::int64_t startOffset) {
        if (state_ != ScanState::Prepare) return false;
        pane_ = pane;
        gate_ = gate;
        anchorOffset_ = startOffset;
        offset_ = startOffset;
        cursorY_ = startOffset + config_.paneHeight / 2;
        desiredStep_ = initialStep();
        coverage_ = SegmentCoverage(pane);
        coverage_.setStart(cursorY_);
        if (pane == 0 || !gate.targetValid || !gate.scrollSupported ||
            (gate.pane != 0 && gate.pane != pane)) {
            state_ = ScanState::Unsupported;
            stopReason_ = ScanStopReason::Unsupported;
            partial_ = true;
            complete_ = false;
            resumable_ = false;
            message_ = L"target unsupported or invalid; no scan started";
            return false;
        }
        state_ = ScanState::Observe;
        stopReason_ = ScanStopReason::None;
        message_ = L"prepared; awaiting first stable sample";
        return true;
    }

    // Observe: read a fresh stable sample, index its verified hits/coverage and check direction.
    // Transitions to Reveal, Advance or Finished.
    bool observe(const StableSample& sample) {
        if (state_ != ScanState::Observe) return false;
        if (!sample.stable) {
            message_ = L"sample not stable; retry later";
            return false;
        }
        ingestSample(sample);
        return afterObserveDecision();
    }

    // Advance: emit exactly one bounded movement request and enter Settle. Repeated calls while one
    // is outstanding are ignored. Foreground target and pointer destination must match.
    std::optional<MovementRequest> advance() {
        if (state_ != ScanState::Advance) return std::nullopt;
        if (!gateReady()) {
            ++blockedRequests_;
            message_ = L"movement blocked: foreground target and pointer destination must match";
            return std::nullopt;
        }
        MovementRequest request;
        request.id = ++nextRequestId_;
        request.pane = pane_;
        request.direction = direction_;
        request.wheelFallback = wheelFallback_;
        if (returnPending_) {
            request.kind = MoveKind::AnchorJump;
            request.step = 0;
            request.targetOffset = anchorOffset_;
            returnPending_ = false;
            lastRequestKind_ = MoveKind::AnchorJump;
            lastRequestedStep_ = 0;
            message_ = L"requested return to start anchor";
        } else {
            request.kind = MoveKind::Step;
            request.step = desiredStep_;
            request.targetOffset = 0;
            lastRequestKind_ = MoveKind::Step;
            lastRequestedStep_ = request.step;
            message_ = L"requested one bounded movement";
        }
        pending_ = request;
        state_ = ScanState::Settle;
        return request;
    }

    // Settle: consume the result and sample for the outstanding request. Stale request ids are
    // ignored. Transitions to Align, Recover, Observe, Paused or Finished.
    bool settle(const MoveResult& result, const StableSample& sample) {
        if (state_ != ScanState::Settle || !pending_) return false;
        if (result.requestId != pending_->id) return false;
        const MovementRequest request = *pending_;
        pending_.reset();
        if (result.parentMovedUnexpectedly) {
            requiresReacquisition_ = true;
            enterRecover(ScanStopReason::ParentMotion,
                         L"unexpected parent motion; retaining last confirmed child position; reacquisition required");
            return true;
        }
        if (result.loading) {
            pendingSample_.reset();
            ++loadingWaits_;
            if (config_.loadingWaitLimit > 0 && loadingWaits_ > config_.loadingWaitLimit) {
                finish(ScanStopReason::LoadingWaitExpired, false, true, true,
                       L"loading/extent growth did not settle within the wait budget");
            } else {
                state_ = ScanState::Paused;
                stopReason_ = ScanStopReason::None;
                message_ = L"content may still be arriving; wait and re-evaluate";
            }
            return true;
        }
        loadingWaits_ = 0;
        if (result.moved && result.stableSample && !result.unchanged) {
            const bool zeroStep = request.kind == MoveKind::Step && result.displacement == 0;
            if (!zeroStep) {
                pendingMoveDisplacement_ = result.displacement;
                pendingSample_ = sample;
                stationaryCount_ = 0;
                state_ = ScanState::Align;
                stopReason_ = ScanStopReason::None;
                message_ = L"movement settled; awaiting alignment";
                return true;
            }
        }
        if (result.moved && !result.stableSample && !result.unchanged) {
            enterRecover(ScanStopReason::AmbiguousOverlap,
                         L"sample not stable after movement; recover with a smaller step");
            return true;
        }
        // Unchanged or ignored movement: recheck target and movement support on a fresh sample.
        pendingSample_.reset();
        candidate_.reset();
        ++stationaryCount_;
        if (config_.stationaryLimit > 0 && stationaryCount_ >= config_.stationaryLimit) {
            const CoverageSide side =
                direction_ == SearchDirection::Down ? CoverageSide::Bottom : CoverageSide::Top;
            const std::int64_t edge = direction_ == SearchDirection::Down
                ? (observedBoundsValid_ ? maxVisibleEnd_ : offset_ + config_.paneHeight)
                : (observedBoundsValid_ ? minVisibleBegin_ : offset_);
            coverage_.markNoFurtherMovement(side, edge);
            finish(ScanStopReason::NoMovement, false, true, true,
                   L"No further movement detected; document end not proven; searched extent retained");
        } else {
            state_ = ScanState::Observe;
            stopReason_ = ScanStopReason::None;
            message_ = L"frame unchanged; recheck target and movement support";
        }
        return true;
    }

    // Align: accept the translation estimate or enter Recover. No coverage is committed yet.
    bool align(const Alignment& alignment) {
        if (state_ != ScanState::Align) return false;
        if (alignment.ambiguous || !alignment.reliable) {
            enterRecover(ScanStopReason::AmbiguousOverlap,
                         L"alignment uncertain; recover with a smaller step");
            return true;
        }
        if (alignment.overshoot) {
            enterRecover(ScanStopReason::Overshoot,
                         L"movement overshot the bounded target; reduce step and recover");
            return true;
        }
        pendingAlignment_ = alignment;
        state_ = ScanState::Index;
        stopReason_ = ScanStopReason::None;
        message_ = L"alignment accepted; ready to index";
        return true;
    }

    // Index: merge the accepted sample into coverage/hits and adapt the next desired step.
    // Transitions to Observe, which requires a fresh stable sample before another movement.
    bool index() {
        if (state_ != ScanState::Index || !pendingSample_) return false;
        const StableSample sample = *pendingSample_;
        pendingSample_.reset();
        offset_ += pendingAlignment_.displacement;
        ingestSample(sample);
        recoveriesUsed_ = 0;
        requiresReacquisition_ = false;
        adaptStep(pendingAlignment_.displacement);
        state_ = ScanState::Observe;
        stopReason_ = ScanStopReason::None;
        message_ = L"indexed; ready for fresh observation";
        return true;
    }

    // Recover: shrink the desired step for one replacement request, or finish partial when retries
    // are exhausted / reacquisition is required after unexpected parent motion.
    bool recover() {
        if (state_ != ScanState::Recover) return false;
        if (requiresReacquisition_) {
            finish(ScanStopReason::ParentMotion, false, true, true,
                   L"unexpected parent motion; last confirmed child position retained; reacquisition required");
            return false;
        }
        const std::size_t limit =
            config_.maxRecoveries > 0 ? static_cast<std::size_t>(config_.maxRecoveries) : 0;
        if (recoveriesUsed_ >= limit) {
            finish(recoverReason_ == ScanStopReason::None ? ScanStopReason::AmbiguousOverlap : recoverReason_,
                   false, true, true, L"recovery limit reached; partial result");
            return false;
        }
        ++recoveriesUsed_;
        const int divisor = std::max(2, config_.recoverStepDivisor);
        desiredStep_ = std::clamp(std::max(minStepValue(), desiredStep_ / divisor),
                                  minStepValue(), maxStepValue());
        pendingSample_.reset();
        pendingAlignment_ = {};
        state_ = ScanState::Advance;
        stopReason_ = ScanStopReason::None;
        message_ = L"recover: reduced desired step; ready for one replacement request";
        return true;
    }

    // Reveal: confirm the verified candidate. Find Next finishes with Found; Find All marks the hit
    // revealed and continues toward boundaries.
    bool confirmReveal() {
        if (state_ != ScanState::Reveal || !candidate_) return false;
        const ObservedHit chosen = *candidate_;
        selectedHit_ = chosen;
        if (!isRevealed(chosen.hit)) revealed_.push_back(chosen.hit);
        candidate_.reset();
        if (mode_ == ScanMode::FindNext) {
            cursorY_ = chosen.top;
            finish(ScanStopReason::Found, false, false, true, L"nearest eligible hit verified");
            return true;
        }
        return afterObserveDecision();
    }

    // ---- commands and external events ----
    // Stop cancels movement immediately and invalidates any outstanding request; no further
    // movement request can be emitted until resume().
    void stop() {
        if (state_ == ScanState::Finished || state_ == ScanState::Unsupported) {
            pending_.reset();
            return;
        }
        cancelPendingRequest();
        finish(ScanStopReason::UserStopped, false, true, true, L"stopped by user");
    }

    // Return is distinct from Stop: it emits an explicit anchor jump request and keeps the scan
    // active (still incomplete if coverage is incomplete).
    std::optional<MovementRequest> returnToStart() {
        if (state_ == ScanState::Prepare || state_ == ScanState::Unsupported ||
            state_ == ScanState::Finished)
            return std::nullopt;
        if (pending_) {
            lastInvalidatedRequest_ = pending_->id;
            ++invalidatedRequests_;
            pending_.reset();
        }
        pendingSample_.reset();
        candidate_.reset();
        MovementRequest request;
        request.id = ++nextRequestId_;
        request.pane = pane_;
        request.direction = direction_;
        request.kind = MoveKind::AnchorJump;
        request.step = 0;
        request.targetOffset = anchorOffset_;
        request.wheelFallback = false;
        pending_ = request;
        lastRequestKind_ = MoveKind::AnchorJump;
        lastRequestedStep_ = 0;
        state_ = ScanState::Settle;
        stopReason_ = ScanStopReason::None;
        message_ = L"return to start anchor requested; scan remains active";
        return request;
    }

    // Reverse direction immediately cancels forward exploration and invalidates any pending move.
    void setDirection(SearchDirection direction) {
        if (direction == direction_) return;
        direction_ = direction;
        ++directionReversals_;
        stationaryCount_ = 0;
        cancelPendingRequest();
        if (state_ == ScanState::Prepare || state_ == ScanState::Unsupported) return;
        if (state_ == ScanState::Finished && !resumable_) return;
        if (state_ == ScanState::Finished) {
            complete_ = false;
            partial_ = false;
            resumable_ = false;
        }
        state_ = ScanState::Observe;
        stopReason_ = ScanStopReason::None;
        message_ = L"direction reversed; forward exploration cancelled; fresh sample required";
    }
    void reverseDirection() {
        setDirection(direction_ == SearchDirection::Down ? SearchDirection::Up : SearchDirection::Down);
    }
    std::uint64_t directionReversalCount() const { return directionReversals_; }

    // Manual interference on the target cancels automatic movement immediately. Manual wheel
    // events over unrelated panels are ignored.
    bool onManualEvent(const ManualEvent& event) {
        if (event.pane != pane_) {
            ++ignoredManualEvents_;
            return false;
        }
        if (state_ == ScanState::Finished || state_ == ScanState::Unsupported) return false;
        cancelPendingRequest();
        cancelledByManual_ = true;
        finish(ScanStopReason::ManualInterference, false, true, true,
               L"manual interference on target cancelled automatic movement");
        return true;
    }

    // Time budget expired or endless feed: stop responsively, explicitly incomplete and resumable.
    void expireTimeBudget() {
        if (state_ == ScanState::Finished || state_ == ScanState::Unsupported) return;
        cancelPendingRequest();
        finish(ScanStopReason::TimeBudget, false, true, true,
               L"time budget expired; open-ended search; Resume available");
    }

    bool resume() {
        if (state_ == ScanState::Paused) {
            state_ = ScanState::Observe;
            stopReason_ = ScanStopReason::None;
            message_ = L"resumed after wait; fresh stable sample required";
            ++resumeCount_;
            return true;
        }
        if (state_ != ScanState::Finished || !resumable_) return false;
        if (stopReason_ == ScanStopReason::Complete || stopReason_ == ScanStopReason::Unsupported)
            return false;
        pending_.reset();
        pendingSample_.reset();
        candidate_.reset();
        returnPending_ = false;
        stationaryCount_ = 0;
        loadingWaits_ = 0;
        recoveriesUsed_ = 0;
        requiresReacquisition_ = false;
        stopReason_ = ScanStopReason::None;
        complete_ = false;
        partial_ = false;
        resumable_ = false;
        state_ = ScanState::Observe;
        message_ = L"resumed; fresh stable sample required";
        ++resumeCount_;
        return true;
    }

    // ---- inspection ----
    ScanState state() const { return state_; }
    ScanStopReason stopReason() const { return stopReason_; }
    bool complete() const { return complete_; }
    bool partial() const { return partial_; }
    bool resumable() const { return resumable_; }
    const std::wstring& message() const { return message_; }
    bool foundTarget() const { return stopReason_ == ScanStopReason::Found && selectedHit_.has_value(); }
    bool requiresReacquisition() const { return requiresReacquisition_; }
    bool cancelledByManual() const { return cancelledByManual_; }
    Id pane() const { return pane_; }
    std::int64_t offset() const { return offset_; }
    std::int64_t cursor() const { return cursorY_; }
    std::int64_t anchorOffset() const { return anchorOffset_; }
    SearchDirection direction() const { return direction_; }
    int desiredStep() const { return desiredStep_; }
    const std::optional<MovementRequest>& pendingRequest() const { return pending_; }
    std::uint64_t lastInvalidatedRequest() const { return lastInvalidatedRequest_; }
    std::uint64_t invalidatedRequestCount() const { return invalidatedRequests_; }
    std::uint64_t blockedRequestCount() const { return blockedRequests_; }
    std::uint64_t ignoredManualEventCount() const { return ignoredManualEvents_; }
    std::uint64_t gapsRecorded() const { return gapsRecorded_; }
    std::uint64_t resumeCount() const { return resumeCount_; }
    std::size_t stationaryCount() const { return stationaryCount_; }
    std::size_t recoveriesUsed() const { return recoveriesUsed_; }
    const SegmentCoverage& coverage() const { return coverage_; }
    const std::vector<ObservedHit>& discoveredHits() const { return hits_; }
    std::optional<ObservedHit> selectedHit() const { return selectedHit_; }
    std::optional<ObservedHit> candidateHit() const { return candidate_; }
    std::size_t confirmedHitCount() const {
        std::size_t count = 0;
        for (const auto& hit : hits_) if (hit.eligible) ++count;
        return count;
    }

    StopReason progressStopReason() const {
        switch (stopReason_) {
        case ScanStopReason::Complete: return StopReason::Complete;
        case ScanStopReason::BoundaryReached: return StopReason::BoundaryReached;
        case ScanStopReason::NoMovement: return StopReason::NoMovement;
        case ScanStopReason::TimeBudget:
        case ScanStopReason::LoadingWaitExpired: return StopReason::TimeBudget;
        case ScanStopReason::OcrFailure: return StopReason::OcrFailure;
        case ScanStopReason::None:
        case ScanStopReason::Found: return StopReason::Searching;
        case ScanStopReason::UserStopped:
        case ScanStopReason::ManualInterference:
        case ScanStopReason::ParentMotion:
        case ScanStopReason::TargetLost:
        case ScanStopReason::Unsupported:
        case ScanStopReason::AmbiguousOverlap:
        case ScanStopReason::Overshoot:
            return StopReason::UserStopped;
        }
        return StopReason::Searching;
    }

    ProgressSnapshot progressSnapshot() const {
        ProgressSnapshot snapshot;
        snapshot.confirmedHits = confirmedHitCount();
        snapshot.direction = direction_;
        snapshot.coverage = coverage_.verifiedIntervals();
        snapshot.unread = coverage_.unread();
        snapshot.recognitionFailures = coverage_.recognitionFailureCount();
        snapshot.stop = progressStopReason();
        if (selectedHit_) {
            std::size_t ordinal = 0;
            std::size_t count = 0;
            for (const auto& hit : hits_) {
                if (!hit.eligible) continue;
                ++count;
                if (hit.hit == selectedHit_->hit) ordinal = count;
            }
            if (ordinal > 0) {
                snapshot.selectedOrdinal = ordinal;
                snapshot.selectedHit = selectedHit_->hit;
            }
        }
        return snapshot;
    }
};

}  // namespace vf
