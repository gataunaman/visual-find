#include "../src/coverage.hpp"
#include "../src/scan_controller.hpp"
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace vf;

static int failures = 0;
static int total = 0;

static void check(bool condition, const std::string& name) {
    ++total;
    if (condition) {
        std::cout << "PASS " << name << '\n';
    } else {
        ++failures;
        std::cout << "FAIL " << name << '\n';
    }
}

// ---------------------------------------------------------------------------------------------
// Deterministic 100-row fixture helpers (rows 8, 48 and 86 match the query)
// ---------------------------------------------------------------------------------------------
static constexpr int kPaneHeight = 800;
static constexpr int kRowHeight = 32;
static constexpr std::int64_t kDocHeight = 100 * kRowHeight;  // 3200
static constexpr std::int64_t kMaxOffset = kDocHeight - kPaneHeight;  // 2400

static TargetGate validGate(Id pane) {
    return TargetGate{true, true, true, true, pane};
}

static ObservedHit rowHit(int row) {
    return ObservedHit{Hit{static_cast<Id>(row), 1, 0, 1},
                       std::int64_t(row) * kRowHeight,
                       std::int64_t(row) * kRowHeight + kRowHeight, true};
}

static StableSample fixtureSample(std::int64_t offset) {
    StableSample sample;
    sample.visibleBegin = offset;
    sample.visibleEnd = offset + kPaneHeight;
    for (int row : {8, 48, 86}) {
        const std::int64_t y = std::int64_t(row) * kRowHeight;
        if (y >= sample.visibleBegin && y < sample.visibleEnd) sample.hits.push_back(rowHit(row));
    }
    if (sample.visibleBegin == 0) sample.providerTopBoundary = 0;
    if (sample.visibleEnd == kDocHeight) sample.providerBottomBoundary = kDocHeight;
    return sample;
}

static StableSample blankSample(std::int64_t begin, std::int64_t end) {
    StableSample sample;
    sample.visibleBegin = begin;
    sample.visibleEnd = end;
    return sample;
}

static std::int64_t clampOffset(std::int64_t value) {
    return std::clamp<std::int64_t>(value, 0, kMaxOffset);
}

static bool driveOneMove(ScanController& controller, std::int64_t& offset,
                         MovementRequest* outRequest = nullptr) {
    auto request = controller.advance();
    if (!request) return false;
    if (outRequest) *outRequest = *request;
    std::int64_t target = offset;
    if (request->kind == MoveKind::AnchorJump) target = request->targetOffset;
    else if (request->direction == SearchDirection::Down) target = offset + request->step;
    else target = offset - request->step;
    target = clampOffset(target);
    const std::int64_t displacement = target - offset;
    const StableSample sample = fixtureSample(target);
    MoveResult result;
    result.requestId = request->id;
    result.moved = true;
    result.displacement = displacement;
    result.stableSample = true;
    if (!controller.settle(result, sample)) return false;
    Alignment alignment;
    alignment.reliable = true;
    alignment.hasOverlap = true;
    alignment.ambiguous = false;
    alignment.overshoot = false;
    alignment.displacement = displacement;
    if (!controller.align(alignment)) return false;
    if (!controller.index()) return false;
    offset = target;
    return controller.observe(sample);
}

// ---------------------------------------------------------------------------------------------
// Coverage model tests
// ---------------------------------------------------------------------------------------------
static void testCoverageFiniteComplete() {
    std::cout << "-- coverage: complete finite document --\n";
    SegmentCoverage coverage(1);
    coverage.setStart(1536);
    coverage.recordStrip(SearchDirection::Down, 1136, 1936);
    coverage.recordStrip(SearchDirection::Down, 1616, 2416);
    coverage.recordStrip(SearchDirection::Down, 2096, 2896);
    coverage.recordStrip(SearchDirection::Down, 2400, 3200);
    coverage.recordStrip(SearchDirection::Up, 832, 1632);
    coverage.recordStrip(SearchDirection::Up, 528, 1328);
    coverage.recordStrip(SearchDirection::Up, 224, 1024);
    coverage.recordStrip(SearchDirection::Up, 0, 800);
    coverage.markProviderBoundary(CoverageSide::Top, 0);
    coverage.markProviderBoundary(CoverageSide::Bottom, kDocHeight);

    check(coverage.verifiedIntervals().size() == 1 &&
          coverage.verifiedIntervals().front() == CoverageInterval{0, kDocHeight},
          "overlapping verified strips merge into one full interval");
    check(coverage.observedExtent() == CoverageInterval{0, kDocHeight} &&
          coverage.verifiedExtent() == CoverageInterval{0, kDocHeight},
          "observed and verified extents cover the finite document");
    check(coverage.isCovered(0, kDocHeight) && coverage.uncoveredWithin(0, kDocHeight).empty(),
          "entire document is covered with no holes");
    check(coverage.explicitGaps().empty() && coverage.recognitionFailureCount() == 0 &&
          coverage.unread().empty(),
          "complete finite document has no gaps or recognition failures");
    check(coverage.isComplete(), "provider boundaries plus full processed coverage is complete");
    check(coverage.sideReachedBoundary(SearchDirection::Down) &&
          coverage.sideReachedBoundary(SearchDirection::Up) && coverage.openDirections().empty() &&
          !coverage.nextOpenDirection(SearchDirection::Down).has_value(),
          "both sides reached their provider boundaries");

    const StopEvaluation done = evaluateEvidence(EvidenceKind::StableProviderBoundary, coverage);
    check(done.stop && done.complete && !done.partial && !done.resumable &&
          done.reason == StopReason::Complete &&
          done.message == L"Traversal complete for provider scope",
          "stable provider boundary with no gaps stops as complete");

    CoverageBook book;
    book.segment(1).addVerified(0, 100);
    book.segment(2).addVerified(200, 300);
    check(book.segments().size() == 2 && book.find(1) && book.find(2) &&
          book.find(1)->isCovered(0, 100) && !book.find(1)->isCovered(200, 300) &&
          book.find(2)->isCovered(200, 300) && !book.find(3),
          "coverage book keeps independent per-pane/segment records");
}

static void testCoverageFromMiddleIncomplete() {
    std::cout << "-- coverage: scan from the middle is incomplete --\n";
    SegmentCoverage coverage(2);
    coverage.setStart(4000);
    coverage.recordStrip(SearchDirection::Down, 4000, 4800);
    coverage.recordStrip(SearchDirection::Down, 4480, 5280);
    coverage.recordStrip(SearchDirection::Down, 5000, 6000);
    coverage.markProviderBoundary(CoverageSide::Bottom, 6000);

    check(coverage.verifiedIntervals().size() == 1 &&
          coverage.verifiedIntervals().front() == CoverageInterval{4000, 6000},
          "downward strips merge from the middle to the bottom boundary");
    check(!coverage.isComplete(), "downward scan from the middle does not establish total coverage");
    check(coverage.sideReachedBoundary(SearchDirection::Down) &&
          !coverage.sideReachedBoundary(SearchDirection::Up),
          "only the downward side reached its provider boundary");
    check(coverage.openDirections() == std::vector<SearchDirection>{SearchDirection::Up},
          "upward side remains open after a downward scan");
    check(coverage.nextOpenDirection(SearchDirection::Down) == SearchDirection::Up,
          "Find All next direction after downward boundary is upward");
    const StopEvaluation boundary =
        evaluateEvidence(EvidenceKind::StableProviderBoundary, coverage);
    check(boundary.stop && !boundary.complete && boundary.partial && boundary.resumable &&
          boundary.reason == StopReason::BoundaryReached,
          "provider boundary reached from middle stops as BoundaryReached, not Complete");

    check(coverage.visited(SearchDirection::Down).size() == 1 &&
          coverage.visited(SearchDirection::Down).front() == CoverageInterval{4000, 6000} &&
          coverage.visited(SearchDirection::Up).empty(),
          "downward visited intervals are tracked separately from upward ones");

    // Find All continues on the remaining side from the known start anchor.
    coverage.recordStrip(SearchDirection::Up, 3600, 4400);
    coverage.recordStrip(SearchDirection::Up, 3200, 4000);
    coverage.recordStrip(SearchDirection::Up, 2800, 3600);
    coverage.markProviderBoundary(CoverageSide::Top, 2800);
    coverage.recordStrip(SearchDirection::Up, 2400, 3200);
    coverage.markProviderBoundary(CoverageSide::Top, 2400);
    check(coverage.verifiedIntervals().size() == 1 &&
          coverage.verifiedIntervals().front() == CoverageInterval{2400, 6000},
          "upward remainder joins downward coverage once fully scanned");
    check(!coverage.visited(SearchDirection::Up).empty() &&
          !coverage.visited(SearchDirection::Down).empty(),
          "both per-side visited interval sets stay populated independently");
    check(coverage.isComplete() && !coverage.nextOpenDirection(SearchDirection::Up).has_value(),
          "both sides completed from boundaries makes the provider scope complete");
}

static void testCoverageGapAndFailure() {
    std::cout << "-- coverage: gaps, large jumps and unread OCR regions --\n";
    SegmentCoverage coverage(3);
    coverage.setStart(1400);
    coverage.addVerified(1000, 1800);
    coverage.markGap(1800, 3000, L"large jump with no overlap; unknown middle interval");
    coverage.addVerified(3000, 3800);

    check(coverage.verifiedIntervals().size() == 2 &&
          coverage.verifiedIntervals()[0] == CoverageInterval{1000, 1800} &&
          coverage.verifiedIntervals()[1] == CoverageInterval{3000, 3800},
          "large jump keeps two disconnected verified intervals (no invented join)");
    check(coverage.observedExtent() == CoverageInterval{1000, 3800},
          "observed extent spans across the unknown middle interval");
    check(coverage.isCovered(1000, 1800) && coverage.isCovered(3000, 3800) &&
          !coverage.isCovered(1800, 3000) && !coverage.isCovered(2999, 3000),
          "unknown middle interval is not covered");
    check(coverage.uncoveredWithin(1000, 3800) ==
          std::vector<CoverageInterval>{CoverageInterval{1800, 3000}},
          "uncoveredWithin reports the middle gap");
    check(coverage.explicitGaps().size() == 1 &&
          coverage.explicitGaps().front() == CoverageInterval{1800, 3000} &&
          coverage.unread().size() == 1 && !coverage.unread().front().recognitionFailure,
          "explicit gap is recorded as non-recognition unread region");
    check(coverage.recognitionFailureCount() == 0,
          "a geometric gap is distinct from a recognition failure");
    const StopEvaluation jump = evaluateEvidence(EvidenceKind::LargeJumpNoOverlap, coverage);
    check(!jump.stop && jump.partial && jump.resumable &&
          jump.message.find(L"Unknown middle interval") != std::wstring::npos,
          "large jump with no overlap records gap and offers to fill it");

    // An OCR failure strip is observed content that was not processed.
    SegmentCoverage failed(4);
    failed.setStart(400);
    failed.markProviderBoundary(CoverageSide::Top, 0);
    failed.markProviderBoundary(CoverageSide::Bottom, 800);
    failed.addObserved(0, 800);
    failed.addVerified(0, 300);
    failed.addRecognitionFailure(300, 500, L"strip OCR failed");
    failed.addVerified(500, 800);
    check(failed.observedExtent() == CoverageInterval{0, 800} &&
          failed.verifiedIntervals().size() == 2 &&
          failed.verifiedExtent() == CoverageInterval{0, 800},
          "observed extent includes the failed strip; verified intervals skip it");
    check(failed.recognitionFailureCount() == 1 && failed.unread().size() == 1 &&
          failed.unread().front().recognitionFailure &&
          failed.unread().front() == UnreadRegion{300, 500, true, L"strip OCR failed"},
          "unread recognition failure region keeps its flag and reason");
    check(failed.explicitGaps().empty() && !failed.isCovered(300, 500) &&
          !failed.isComplete(),
          "OCR failure keeps scope incomplete even with both provider boundaries");
    check(coverageSnapshot(failed).stop == StopReason::OcrFailure &&
          coverageSnapshot(failed).recognitionFailures == 1,
          "coverage snapshot reports OCR failure");
    const StopEvaluation retry = evaluateEvidence(EvidenceKind::OcrFailureStrip, failed);
    check(!retry.stop && retry.retryEligible && retry.partial && retry.reason == StopReason::OcrFailure,
          "first OCR failure strip is eligible for the one full-width retry");
    const StopEvaluation partial =
        evaluateEvidence(EvidenceKind::OcrFailureStrip, failed, 0, 2, true);
    check(partial.stop && !partial.retryEligible && partial.partial && partial.resumable &&
          partial.reason == StopReason::OcrFailure,
          "after retry OCR failure stops as partial OcrFailure");
    failed.addVerified(300, 500);
    check(failed.unread().empty() && failed.isComplete(),
          "successful retry resolving the failed strip makes coverage complete");
}

static void testCoverageStoppingEvidence() {
    std::cout << "-- coverage: stationary, loading, time budget --\n";
    SegmentCoverage stationary(5);
    stationary.setStart(1000);
    stationary.addVerified(1000, 1800);
    stationary.markNoFurtherMovement(CoverageSide::Bottom, 1800);
    check(!stationary.isComplete() && !stationary.bottomEvidence().provider() &&
          stationary.bottomEvidence().evidence == BoundaryEvidence::NoFurtherMovement &&
          stationary.bottomEvidence().position == 1800,
          "stationary evidence is recorded but never marks the document complete");
    const StopEvaluation once = evaluateEvidence(EvidenceKind::UnchangedFrame, stationary, 1, 2);
    check(!once.stop && !once.wait && once.reason == StopReason::Searching &&
          once.message.find(L"recheck target") != std::wstring::npos,
          "first unchanged frame rechecks target and movement support");
    const StopEvaluation stopped = evaluateEvidence(EvidenceKind::UnchangedFrame, stationary, 2, 2);
    check(stopped.stop && stopped.partial && stopped.resumable && !stopped.complete &&
          stopped.reason == StopReason::NoMovement &&
          stopped.message == L"No further movement detected",
          "repeated stationary captures stop with 'No further movement detected' as NoMovement");

    const StopEvaluation loading = evaluateEvidence(EvidenceKind::LoadingOrGrowingExtent, stationary);
    check(!loading.stop && loading.wait && loading.partial && loading.resumable &&
          loading.reason == StopReason::Searching,
          "loading/growing extent waits within budget and re-evaluates");

    const StopEvaluation budget = evaluateEvidence(EvidenceKind::EndlessOrTimeBudget, stationary);
    check(budget.stop && budget.partial && budget.resumable && !budget.complete &&
          budget.reason == StopReason::TimeBudget &&
          budget.message.find(L"Resume") != std::wstring::npos,
          "endless feed or time budget stops as open-ended TimeBudget with Resume");
}

// ---------------------------------------------------------------------------------------------
// Scan controller tests
// ---------------------------------------------------------------------------------------------
static void testFindNextDownAndStates() {
    std::cout << "-- scan: Find Next down on 100-row fixture --\n";
    ScanController controller;
    controller.setConfig(ScanConfig{kPaneHeight});
    controller.setMode(ScanMode::FindNext);
    controller.setDirection(SearchDirection::Down);
    check(controller.prepare(1, validGate(1), 1136), "Prepare accepts valid target and saves anchor");
    check(controller.state() == ScanState::Observe && controller.cursor() == 1536 &&
          controller.coverage().start() == 1536 && controller.anchorOffset() == 1136,
          "Prepare -> Observe with center cursor and start anchor");

    std::int64_t offset = 1136;
    const StableSample initial = fixtureSample(offset);
    check(controller.observe(initial) && controller.state() == ScanState::Advance,
          "Observe reads initial frame; row 48 at cursor is current, so Advance");

    const auto first = controller.advance();
    check(first.has_value() && first->id == 1 && first->kind == MoveKind::Step &&
          first->direction == SearchDirection::Down && first->step == 480 &&
          first->pane == 1 && !first->wheelFallback,
          "first desired step is 480 = 60% of 800 usable pane height");
    check(controller.state() == ScanState::Settle && controller.pendingRequest().has_value(),
          "Advance emits one request and enters Settle");
    check(!controller.advance().has_value() && controller.state() == ScanState::Settle,
          "repeated advance while one request is outstanding is ignored");

    const StableSample next = fixtureSample(1616);
    MoveResult stale;
    stale.requestId = first->id + 99;
    stale.moved = true;
    stale.displacement = 480;
    stale.stableSample = true;
    check(!controller.settle(stale, next) && controller.state() == ScanState::Settle &&
          controller.pendingRequest().has_value(),
          "settle ignores a stale request id and keeps the outstanding request");

    MoveResult move1;
    move1.requestId = first->id;
    move1.moved = true;
    move1.displacement = 480;
    move1.stableSample = true;
    check(controller.settle(move1, next) && controller.state() == ScanState::Align &&
          !controller.pendingRequest().has_value(),
          "Settle consumes the result and enters Align");
    check(!controller.index() && !controller.advance().has_value(),
          "Index/Advance refused in the wrong state");
    Alignment align1;
    align1.displacement = 480;
    check(controller.align(align1) && controller.state() == ScanState::Index,
          "Align accepts reliable overlapping translation and enters Index");
    check(controller.index() && controller.state() == ScanState::Observe &&
          controller.offset() == 1616,
          "Index commits coverage/position and returns to Observe");
    offset = 1616;
    check(!controller.advance().has_value(),
          "fresh stable sample required in Observe before another move");
    check(controller.observe(next) && controller.state() == ScanState::Advance,
          "fresh sample in Observe advances toward next move");

    // Second move reaches row 86.
    MovementRequest secondReq;
    check(driveOneMove(controller, offset, &secondReq) && secondReq.id == 2 &&
          secondReq.step == 480 && controller.state() == ScanState::Reveal,
          "second explicit move reveals row 86 candidate");
    check(controller.candidateHit() && controller.candidateHit()->hit.block == 86 &&
          controller.selectedHit().has_value() == false,
          "verified candidate is row 86 and not selected before confirmation");
    check(controller.confirmReveal() && controller.state() == ScanState::Finished &&
          controller.stopReason() == ScanStopReason::Found && controller.foundTarget(),
          "Find Next stops immediately once the nearest eligible hit is verified");
    check(controller.selectedHit() && controller.selectedHit()->hit.block == 86 &&
          controller.discoveredHits().size() == 2 &&
          controller.confirmedHitCount() == 2,
          "selected hit is row 86; rows 48 and 86 were discovered without row 8");
    check(controller.coverage().isCovered(1136, 2896) &&
          !controller.coverage().isCovered(3000, 3200),
          "Find Next stopped before scanning the rest of the document");
    check(!controller.advance().has_value() && !controller.pendingRequest().has_value(),
          "no movement request is emitted after Find Next stops");
    const ProgressSnapshot snap = controller.progressSnapshot();
    check(snap.stop == StopReason::Searching && snap.selectedHit &&
          snap.selectedHit->block == 86 && snap.confirmedHits == 2 &&
          snap.selectedOrdinal == 2,
          "progress snapshot exposes selected hit and ordinal");
}

static void testFindNextUpAndReversal() {
    std::cout << "-- scan: previous/up and direction reversal --\n";
    {
        ScanController controller;
        controller.setConfig(ScanConfig{kPaneHeight});
        controller.setMode(ScanMode::FindNext);
        controller.setDirection(SearchDirection::Up);
        controller.prepare(1, validGate(1), 1136);
        std::int64_t offset = 1136;
        check(controller.observe(fixtureSample(offset)) && controller.state() == ScanState::Advance,
              "upward Find Next starts at middle above row 48");
        for (int guard = 0; guard < 20 && controller.state() != ScanState::Finished; ++guard) {
            if (controller.state() == ScanState::Reveal) {
                controller.confirmReveal();
            } else {
                check(driveOneMove(controller, offset), "upward move pipeline succeeds");
            }
        }
        check(controller.state() == ScanState::Finished &&
              controller.stopReason() == ScanStopReason::Found &&
              controller.selectedHit() && controller.selectedHit()->hit.block == 8,
              "previous/up stops at nearest eligible hit row 8");
        check(offset == 176 && controller.coverage().isCovered(176, 1936),
              "upward scan visited only the strip above the start");
    }
    {
        ScanController controller;
        controller.setConfig(ScanConfig{kPaneHeight});
        controller.setMode(ScanMode::FindNext);
        controller.setDirection(SearchDirection::Down);
        controller.prepare(2, validGate(2), 1136);
        std::int64_t offset = 1136;
        controller.observe(fixtureSample(offset));
        const auto forward = controller.advance();
        check(forward.has_value() && forward->direction == SearchDirection::Down,
              "forward exploration request is pending");
        controller.reverseDirection();
        check(controller.direction() == SearchDirection::Up &&
              controller.directionReversalCount() == 1 &&
              !controller.pendingRequest().has_value() &&
              controller.lastInvalidatedRequest() == forward->id &&
              controller.invalidatedRequestCount() == 1 &&
              controller.state() == ScanState::Observe,
              "direction reversal cancels forward exploration and invalidates the pending request");
        MoveResult late;
        late.requestId = forward->id;
        late.moved = true;
        late.displacement = 480;
        late.stableSample = true;
        check(!controller.settle(late, fixtureSample(1616)) &&
              controller.state() == ScanState::Observe,
              "late forward result is rejected after reversal");
        check(!controller.advance().has_value(),
              "no move follows reversal without a fresh stable sample");
        controller.observe(fixtureSample(offset));
        const auto backward = controller.advance();
        check(backward.has_value() && backward->direction == SearchDirection::Up &&
              backward->id > forward->id && backward->step == 480,
              "new request after reversal moves upward");
        check(controller.coverage().verifiedIntervals().size() == 1 &&
              controller.coverage().verifiedIntervals().front() == CoverageInterval{1136, 1936},
              "cancelled forward movement did not join any coverage");
    }
}

static void testFindAllBoundariesAndAnchorReturn() {
    std::cout << "-- scan: Find All boundaries, anchor return and completion --\n";
    ScanController controller;
    controller.setConfig(ScanConfig{kPaneHeight});
    controller.setMode(ScanMode::FindAll);
    controller.setDirection(SearchDirection::Down);
    controller.prepare(3, validGate(3), 1136);
    std::int64_t offset = 1136;
    check(controller.observe(fixtureSample(offset)) && controller.state() == ScanState::Reveal &&
          controller.candidateHit() && controller.candidateHit()->hit.block == 48,
          "Find All includes current occurrence row 48 first");

    std::vector<int> revealedRows;
    bool sawAnchorJumpToStart = false;
    bool sawDirectionSwitch = false;
    int moves = 0;
    for (int guard = 0; guard < 60 && controller.state() != ScanState::Finished; ++guard) {
        if (controller.state() == ScanState::Reveal) {
            revealedRows.push_back(static_cast<int>(controller.candidateHit()->hit.block));
            check(controller.confirmReveal(), "Find All reveals hit and continues");
        } else if (controller.state() == ScanState::Advance) {
            MovementRequest request;
            check(driveOneMove(controller, offset, &request), "Find All movement pipeline succeeds");
            ++moves;
            if (request.kind == MoveKind::AnchorJump) {
                if (request.targetOffset == 1136 && request.direction == SearchDirection::Up)
                    sawAnchorJumpToStart = true;
                if (request.direction == SearchDirection::Up) sawDirectionSwitch = true;
            }
        } else {
            check(false, "unexpected state during Find All");
            break;
        }
    }
    check(controller.state() == ScanState::Finished &&
          controller.stopReason() == ScanStopReason::Complete &&
          controller.complete() && !controller.partial() && !controller.resumable(),
          "Find All finishes complete on the finite document");
    check(revealedRows == (std::vector<int>{48, 86, 8}),
          "Find All reveals rows 48, 86 downward then row 8 on the remaining upward side");
    check(sawAnchorJumpToStart && sawDirectionSwitch,
          "Find All reaches one boundary then returns to the known start anchor and reverses");
    check(moves >= 6 && controller.coverage().isComplete() &&
          controller.coverage().isCovered(0, kDocHeight) &&
          controller.coverage().isComplete(),
          "Find All covers the full document from both sides");
    check(!controller.coverage().visited(SearchDirection::Down).empty() &&
          !controller.coverage().visited(SearchDirection::Up).empty(),
          "separate downward and upward visited interval sets were maintained");
    check(controller.selectedHit() && controller.selectedHit()->hit.block == 8 &&
          controller.confirmedHitCount() == 3 &&
          controller.discoveredHits().size() == 3,
          "all three matching rows are confirmed and row 8 is the last selection");
    const ProgressSnapshot snap = controller.progressSnapshot();
    check(snap.stop == StopReason::Complete && snap.confirmedHits == 3 &&
          snap.selectedOrdinal == 1 && snap.selectedHit && snap.selectedHit->block == 8,
          "completed snapshot carries final count and selected identity");
    const std::wstring dot = L" \u00B7 ";
    check(formatProgress(snap) == L"1 of 3" + dot + L"scan complete",
          "complete Find All displays '1 of 3 · scan complete'");
}

static void testNestedParentMotion() {
    std::cout << "-- scan: nested child end / unexpected parent motion --\n";
    ScanController controller;
    controller.setConfig(ScanConfig{kPaneHeight});
    controller.setMode(ScanMode::FindNext);
    controller.prepare(4, validGate(4), 1136);
    const StableSample initial = blankSample(1136, 1936);
    controller.observe(initial);
    const auto request = controller.advance();
    check(request.has_value(), "child movement request issued");
    StableSample parentContent = blankSample(1616, 2416);
    parentContent.hits.push_back(ObservedHit{Hit{999, 1, 0, 1}, 1800, 1832, true});
    MoveResult result;
    result.requestId = request->id;
    result.moved = true;
    result.displacement = 480;
    result.stableSample = true;
    result.parentMovedUnexpectedly = true;
    check(controller.settle(result, parentContent) && controller.state() == ScanState::Recover &&
          controller.stopReason() == ScanStopReason::ParentMotion &&
          controller.requiresReacquisition() && !controller.pendingRequest().has_value(),
          "unexpected parent motion stops movement and marks view for reacquisition");
    check(controller.offset() == 1136 &&
          controller.coverage().verifiedIntervals().size() == 1 &&
          controller.coverage().verifiedIntervals().front() == CoverageInterval{1136, 1936} &&
          controller.discoveredHits().empty(),
          "last confirmed child position retained; parent content is not appended to child");
    check(!controller.recover() && controller.state() == ScanState::Finished &&
          controller.stopReason() == ScanStopReason::ParentMotion &&
          controller.partial() && controller.resumable() && !controller.complete(),
          "unexpected parent motion ends in partial ParentMotion recovery outcome");
    check(controller.coverage().verifiedIntervals().size() == 1 &&
          controller.discoveredHits().empty() && !controller.advance().has_value(),
          "no parent content or further movement is accepted after child scan stops");
}

static void testLargeJumpGap() {
    std::cout << "-- scan: large jump leaves unknown middle gap --\n";
    ScanController controller;
    controller.setConfig(ScanConfig{kPaneHeight});
    controller.setMode(ScanMode::FindNext);
    controller.prepare(5, validGate(5), 1000);
    const StableSample first = blankSample(1000, 1800);
    controller.observe(first);
    const auto request = controller.advance();
    check(request.has_value(), "first movement request issued");

    const StableSample jumped = blankSample(3000, 3800);
    MoveResult result;
    result.requestId = request->id;
    result.moved = true;
    result.displacement = 2000;
    result.stableSample = true;
    check(controller.settle(result, jumped) && controller.state() == ScanState::Align,
          "large moved result settles into Align");
    Alignment alignment;
    alignment.reliable = true;
    alignment.hasOverlap = false;
    alignment.displacement = 2000;
    check(controller.align(alignment) && controller.state() == ScanState::Index &&
          controller.index() && controller.state() == ScanState::Observe &&
          controller.offset() == 3000,
          "no-overlap alignment is accepted as a new segment instead of a contiguous join");
    const SegmentCoverage& coverage = controller.coverage();
    check(coverage.verifiedIntervals().size() == 2 &&
          coverage.verifiedIntervals()[0] == CoverageInterval{1000, 1800} &&
          coverage.verifiedIntervals()[1] == CoverageInterval{3000, 3800},
          "coverage has two separate verified islands after the jump");
    check(coverage.explicitGaps().size() == 1 &&
          coverage.explicitGaps().front() == CoverageInterval{1800, 3000} &&
          coverage.uncoveredWithin(1800, 3000) ==
              std::vector<CoverageInterval>{CoverageInterval{1800, 3000}} &&
          !coverage.isCovered(1800, 3000),
          "unknown middle interval stays an explicit gap with no invented coverage join");
    check(coverage.observedExtent() == CoverageInterval{1000, 3800} &&
          controller.gapsRecorded() == 1,
          "observed extent includes the jump; gap recorded once");

    controller.observe(jumped);
    const auto next = controller.advance();
    check(next.has_value(), "scan can continue from the new segment");
    const StableSample more = blankSample(3480, 4280);
    MoveResult r2;
    r2.requestId = next->id;
    r2.moved = true;
    r2.displacement = 480;
    r2.stableSample = true;
    controller.settle(r2, more);
    Alignment a2;
    a2.displacement = 480;
    controller.align(a2);
    controller.index();
    controller.observe(more);
    check(controller.coverage().explicitGaps().size() == 1 &&
          controller.coverage().explicitGaps().front() == CoverageInterval{1800, 3000},
          "gap remains after further overlapping scanning; it is not filled by inference");
}

static void testOcrFailureStrip() {
    std::cout << "-- scan: OCR failure on one strip --\n";
    ScanController controller;
    controller.setConfig(ScanConfig{kPaneHeight});
    controller.setMode(ScanMode::FindNext);
    controller.prepare(6, validGate(6), 0);
    StableSample initial = blankSample(0, 800);
    initial.providerTopBoundary = 0;
    initial.recognitionFailure = RecognitionFailure{300, 500, L"strip OCR failed"};
    check(controller.observe(initial) && controller.state() == ScanState::Advance,
          "initial frame with OCR failure on one strip still advances");
    check(controller.coverage().recognitionFailureCount() == 1 &&
          controller.coverage().unread().size() == 1 &&
          controller.coverage().unread().front().recognitionFailure &&
          !controller.coverage().isCovered(300, 500),
          "failed strip becomes an unread recognition-failure region, not verified coverage");

    const auto request = controller.advance();
    StableSample second = blankSample(400, 1200);
    second.providerBottomBoundary = 1200;
    MoveResult result;
    result.requestId = request->id;
    result.moved = true;
    result.displacement = 400;
    result.stableSample = true;
    controller.settle(result, second);
    Alignment alignment;
    alignment.displacement = 400;
    controller.align(alignment);
    controller.index();
    controller.observe(second);
    check(controller.state() == ScanState::Finished &&
          controller.stopReason() == ScanStopReason::OcrFailure &&
          controller.partial() && !controller.complete() && controller.resumable(),
          "OCR failure ends traversal as partial, not complete");
    check(controller.coverage().recognitionFailureCount() == 1 &&
          !controller.coverage().isComplete() &&
          controller.coverage().topEvidence().provider() &&
          controller.coverage().bottomEvidence().provider(),
          "both provider boundaries are present but unread failure keeps coverage incomplete");
    const ProgressSnapshot snap = controller.progressSnapshot();
    check(snap.stop == StopReason::OcrFailure && snap.recognitionFailures == 1 &&
          snap.unread.size() == 1 && snap.unread.front().recognitionFailure,
          "progress snapshot reports OCR failure and unread region");
}

static void testStationaryAndTimeBudget() {
    std::cout << "-- scan: stationary captures and time budget --\n";
    {
        ScanController controller;
        ScanConfig config;
        config.paneHeight = kPaneHeight;
        config.stationaryLimit = 2;
        controller.setConfig(config);
        controller.setMode(ScanMode::FindNext);
        controller.prepare(7, validGate(7), 1136);
        std::int64_t offset = 1136;
        const StableSample sample = fixtureSample(offset);
        controller.observe(sample);
        for (int cycle = 0; cycle < 2; ++cycle) {
            const auto request = controller.advance();
            check(request.has_value(), "movement request issued before stationary result");
            MoveResult unchanged;
            unchanged.requestId = request->id;
            unchanged.moved = false;
            unchanged.displacement = 0;
            unchanged.unchanged = true;
            unchanged.stableSample = true;
            check(controller.settle(unchanged, sample), "unchanged result settles");
            if (cycle == 0) {
                check(controller.state() == ScanState::Observe &&
                      controller.stationaryCount() == 1 &&
                      controller.stopReason() == ScanStopReason::None,
                      "first unchanged frame goes back to Observe to recheck target");
                check(controller.observe(sample) && controller.state() == ScanState::Advance,
                      "fresh sample after unchanged frame allows recheck");
            }
        }
        check(controller.state() == ScanState::Finished &&
              controller.stopReason() == ScanStopReason::NoMovement &&
              controller.partial() && controller.resumable() && !controller.complete() &&
              controller.message().find(L"No further movement detected") != std::wstring::npos,
              "repeated stationary captures stop with 'No further movement detected'");
        check(!controller.coverage().isComplete() &&
              controller.coverage().bottomEvidence().evidence == BoundaryEvidence::NoFurtherMovement &&
              !controller.coverage().bottomEvidence().provider(),
              "stationary stop records evidence but does not mark the document complete");
        check(controller.progressStopReason() == StopReason::NoMovement,
              "progress stop reason is NoMovement");
        check(controller.resume() && controller.state() == ScanState::Observe &&
              controller.stopReason() == ScanStopReason::None && controller.resumeCount() == 1,
              "stationary stop can resume explicitly");
    }
    {
        ScanController controller;
        controller.setConfig(ScanConfig{kPaneHeight});
        controller.setMode(ScanMode::FindNext);
        controller.prepare(8, validGate(8), 1136);
        std::int64_t offset = 1136;
        const StableSample sample = fixtureSample(offset);
        controller.observe(sample);
        const auto request = controller.advance();
        check(request.has_value(), "endless-feed scan has one pending movement");
        controller.expireTimeBudget();
        check(controller.state() == ScanState::Finished &&
              controller.stopReason() == ScanStopReason::TimeBudget &&
              controller.partial() && controller.resumable() && !controller.complete() &&
              !controller.pendingRequest().has_value() &&
              controller.lastInvalidatedRequest() == request->id &&
              controller.invalidatedRequestCount() == 1,
              "time budget stops responsively and invalidates the pending request");
        check(!controller.advance().has_value() &&
              !controller.settle(MoveResult{request->id, true, 480, false, true}, fixtureSample(1616)),
              "no movement or late result accepted after time-budget stop");
        const ProgressSnapshot snap = controller.progressSnapshot();
        const std::wstring dot = L" \u00B7 ";
        check(snap.stop == StopReason::TimeBudget && snap.confirmedHits == 1 &&
              formatProgress(snap) == L"1 of 1 found" + dot + L"paused",
              "time-budget stop displays incomplete paused state");
        check(controller.resume() && controller.state() == ScanState::Observe &&
              controller.stopReason() == ScanStopReason::None,
              "time-budget stop is explicitly resumable");
        controller.observe(sample);
        const auto resumedRequest = controller.advance();
        check(resumedRequest.has_value() && resumedRequest->id > request->id,
              "resumed scan can emit a fresh movement request");
        (void)offset;
    }
}

static void testManualStopReturnAndGate() {
    std::cout << "-- scan: manual interference, Stop vs Return, target gate --\n";
    {
        ScanController controller;
        controller.setConfig(ScanConfig{kPaneHeight});
        controller.setMode(ScanMode::FindNext);
        controller.prepare(9, validGate(9), 1136);
        std::int64_t offset = 1136;
        controller.observe(fixtureSample(offset));
        const auto request = controller.advance();
        check(request.has_value(), "automatic movement pending before manual input");

        check(!controller.onManualEvent(ManualEvent{999, true, true}) &&
              controller.ignoredManualEventCount() == 1 &&
              controller.state() == ScanState::Settle && controller.pendingRequest().has_value() &&
              controller.pendingRequest()->id == request->id,
              "manual wheel event over an unrelated panel is ignored");
        check(controller.onManualEvent(ManualEvent{9, true, true}) &&
              controller.state() == ScanState::Finished &&
              controller.stopReason() == ScanStopReason::ManualInterference &&
              controller.cancelledByManual() && controller.partial() && controller.resumable() &&
              !controller.pendingRequest().has_value() &&
              controller.lastInvalidatedRequest() == request->id &&
              controller.invalidatedRequestCount() == 1,
              "manual interference on target cancels movement and invalidates pending request");
        MoveResult late;
        late.requestId = request->id;
        late.moved = true;
        late.displacement = 480;
        late.stableSample = true;
        check(!controller.settle(late, fixtureSample(1616)) && !controller.advance().has_value(),
              "no movement commands accepted after manual cancellation");
        check(controller.coverage().verifiedIntervals().front() == CoverageInterval{1136, 1936},
              "manual cancellation did not apply the late movement to coverage");
    }
    {
        ScanController controller;
        controller.setConfig(ScanConfig{kPaneHeight});
        controller.setMode(ScanMode::FindNext);
        controller.prepare(10, validGate(10), 1136);
        std::int64_t offset = 1136;
        controller.observe(fixtureSample(offset));
        const auto request = controller.advance();
        controller.stop();
        check(controller.state() == ScanState::Finished &&
              controller.stopReason() == ScanStopReason::UserStopped &&
              controller.partial() && controller.resumable() &&
              !controller.pendingRequest().has_value() &&
              controller.invalidatedRequestCount() == 1 &&
              controller.lastInvalidatedRequest() == request->id,
              "Stop cancels movement immediately and invalidates the pending request");
        check(!controller.advance().has_value() &&
              !controller.settle(MoveResult{request->id, true, 480, false, true},
                                 fixtureSample(1616)),
              "zero further movement commands or results after Stop");
        check(controller.resume() && controller.state() == ScanState::Observe,
              "Stop can be followed by an explicit resume");
    }
    {
        ScanController controller;
        controller.setConfig(ScanConfig{kPaneHeight});
        controller.setMode(ScanMode::FindNext);
        controller.prepare(11, validGate(11), 1136);
        std::int64_t offset = 1136;
        controller.observe(fixtureSample(offset));
        check(driveOneMove(controller, offset) && offset == 1616,
              "scan moved down to 1616 before Return");
        const auto returned = controller.returnToStart();
        check(returned.has_value() && returned->kind == MoveKind::AnchorJump &&
              returned->targetOffset == 1136 && controller.state() == ScanState::Settle &&
              controller.stopReason() == ScanStopReason::None && !controller.complete(),
              "Return emits a distinct anchor-jump request and keeps the scan active");
        const StableSample anchorSample = fixtureSample(1136);
        MoveResult result;
        result.requestId = returned->id;
        result.moved = true;
        result.displacement = -480;
        result.stableSample = true;
        controller.settle(result, anchorSample);
        Alignment alignment;
        alignment.displacement = -480;
        controller.align(alignment);
        controller.index();
        check(controller.offset() == 1136 && controller.state() == ScanState::Observe &&
              controller.stopReason() == ScanStopReason::None,
              "Return restores the start anchor without marking the scan stopped");
        check(controller.observe(anchorSample) && controller.state() == ScanState::Advance,
              "scan continues in Observe/Advance after Return");
    }
    {
        ScanController controller;
        controller.setConfig(ScanConfig{kPaneHeight});
        controller.setMode(ScanMode::FindNext);
        TargetGate gate = validGate(12);
        gate.foreground = false;
        controller.prepare(12, gate, 1136);
        controller.observe(fixtureSample(1136));
        check(!controller.advance().has_value() && controller.blockedRequestCount() == 1 &&
              controller.state() == ScanState::Advance && !controller.pendingRequest().has_value(),
              "foreground mismatch blocks movement request");
        gate.foreground = true;
        gate.pointerMatches = false;
        controller.updateGate(gate);
        check(!controller.advance().has_value() && controller.blockedRequestCount() == 2 &&
              !controller.pendingRequest().has_value(),
              "pointer destination mismatch blocks movement request");
        gate.pointerMatches = true;
        controller.updateGate(gate);
        const auto request = controller.advance();
        check(request.has_value() && request->direction == SearchDirection::Down,
              "matching foreground and pointer destination allows movement");

        ScanController unsupported;
        TargetGate invalid = validGate(13);
        invalid.targetValid = false;
        check(!unsupported.prepare(13, invalid, 0) &&
              unsupported.state() == ScanState::Unsupported &&
              unsupported.stopReason() == ScanStopReason::Unsupported,
              "Prepare rejects an invalid target as Unsupported");
        TargetGate noScroll = validGate(14);
        noScroll.scrollSupported = false;
        ScanController noScrollController;
        check(!noScrollController.prepare(14, noScroll, 0) &&
              noScrollController.state() == ScanState::Unsupported,
              "Prepare rejects a pane without scroll support as Unsupported");
    }
}

static void testStepAdaptationAndRecovery() {
    std::cout << "-- scan: step adaptation, overshoot recovery and bounded retries --\n";
    ScanController controller;
    ScanConfig config;
    config.paneHeight = kPaneHeight;
    config.maxRecoveries = 2;
    controller.setConfig(config);
    controller.setMode(ScanMode::FindNext);
    controller.prepare(15, validGate(15), 1136);
    const StableSample initial = blankSample(1136, 1936);
    controller.observe(initial);
    const auto first = controller.advance();
    check(first.has_value() && first->step == 480, "initial desired step is 480");

    const StableSample afterShort = blankSample(1536, 2336);
    MoveResult shortMove;
    shortMove.requestId = first->id;
    shortMove.moved = true;
    shortMove.displacement = 400;
    shortMove.stableSample = true;
    controller.settle(shortMove, afterShort);
    Alignment shortAlign;
    shortAlign.displacement = 400;
    controller.align(shortAlign);
    controller.index();
    check(controller.desiredStep() == 400,
          "next requested step adapts to observed displacement (480 -> 400)");
    controller.observe(afterShort);
    const auto second = controller.advance();
    check(second.has_value() && second->step == 400, "second request uses adapted step 400");

    const StableSample overshot = blankSample(2236, 3036);
    MoveResult overshootMove;
    overshootMove.requestId = second->id;
    overshootMove.moved = true;
    overshootMove.displacement = 700;
    overshootMove.stableSample = true;
    controller.settle(overshootMove, overshot);
    Alignment overshootAlign;
    overshootAlign.reliable = true;
    overshootAlign.hasOverlap = false;
    overshootAlign.overshoot = true;
    overshootAlign.displacement = 700;
    controller.align(overshootAlign);
    check(controller.state() == ScanState::Recover &&
          controller.stopReason() == ScanStopReason::Overshoot &&
          controller.desiredStep() == 400,
          "overshoot enters Recover without committing coverage");
    check(controller.recover() && controller.state() == ScanState::Advance &&
          controller.recoveriesUsed() == 1 && controller.desiredStep() == 200,
          "recover reduces desired step on overshoot (400 -> 200) and allows one replacement request");
    const auto third = controller.advance();
    check(third.has_value() && third->step == 200, "replacement request uses reduced step 200");

    const StableSample ambSample = blankSample(2436, 3236);
    MoveResult thirdMove;
    thirdMove.requestId = third->id;
    thirdMove.moved = true;
    thirdMove.displacement = 200;
    thirdMove.stableSample = true;
    controller.settle(thirdMove, ambSample);
    Alignment ambiguous;
    ambiguous.ambiguous = true;
    ambiguous.displacement = 200;
    controller.align(ambiguous);
    check(controller.state() == ScanState::Recover &&
          controller.stopReason() == ScanStopReason::AmbiguousOverlap,
          "ambiguous alignment enters Recover");
    check(controller.recover() && controller.recoveriesUsed() == 2 &&
          controller.desiredStep() == 100,
          "second recovery reduces step again (200 -> 100)");
    const auto fourth = controller.advance();
    check(fourth.has_value() && fourth->step == 100, "third request uses step 100");
    MoveResult fourthMove;
    fourthMove.requestId = fourth->id;
    fourthMove.moved = true;
    fourthMove.displacement = 100;
    fourthMove.stableSample = true;
    controller.settle(fourthMove, blankSample(2536, 3336));
    controller.align(ambiguous);
    check(controller.state() == ScanState::Recover, "third ambiguous alignment enters Recover");
    check(!controller.recover() && controller.state() == ScanState::Finished &&
          controller.stopReason() == ScanStopReason::AmbiguousOverlap &&
          controller.partial() && controller.resumable() && controller.recoveriesUsed() == 2,
          "retries are bounded: recovery limit ends in partial result");
    check(controller.coverage().verifiedIntervals().size() == 1 &&
          controller.coverage().verifiedIntervals().front() == CoverageInterval{1136, 2336},
          "recovered/abandoned movements did not invent coverage");

    // Loading/extent growth pauses and can resume; exceeding the wait budget ends partial.
    ScanController loading;
    ScanConfig waitConfig;
    waitConfig.paneHeight = kPaneHeight;
    waitConfig.loadingWaitLimit = 1;
    loading.setConfig(waitConfig);
    loading.setMode(ScanMode::FindNext);
    loading.prepare(16, validGate(16), 1136);
    loading.observe(blankSample(1136, 1936));
    const auto loadReq = loading.advance();
    MoveResult waiting;
    waiting.requestId = loadReq->id;
    waiting.loading = true;
    loading.settle(waiting, blankSample(1136, 1936));
    check(loading.state() == ScanState::Paused && loading.stopReason() == ScanStopReason::None,
          "loading/growing extent pauses for bounded re-evaluation");
    check(loading.resume() && loading.state() == ScanState::Observe,
          "loading pause can be resumed to observe again");
    loading.observe(blankSample(1136, 1936));
    const auto loadReq2 = loading.advance();
    MoveResult waiting2;
    waiting2.requestId = loadReq2->id;
    waiting2.loading = true;
    loading.settle(waiting2, blankSample(1136, 1936));
    check(loading.state() == ScanState::Finished &&
          loading.stopReason() == ScanStopReason::LoadingWaitExpired &&
          loading.partial() && loading.resumable(),
          "exceeding loading wait budget ends partial and resumable");
}

int main() {
    testCoverageFiniteComplete();
    testCoverageFromMiddleIncomplete();
    testCoverageGapAndFailure();
    testCoverageStoppingEvidence();
    testFindNextDownAndStates();
    testFindNextUpAndReversal();
    testFindAllBoundariesAndAnchorReturn();
    testNestedParentMotion();
    testLargeJumpGap();
    testOcrFailureStrip();
    testStationaryAndTimeBudget();
    testManualStopReturnAndGate();
    testStepAdaptationAndRecovery();

    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) {
        std::cout << failures << " FAILED\n";
        return 1;
    }
    std::cout << "ALL PASS\n";
    return 0;
}
