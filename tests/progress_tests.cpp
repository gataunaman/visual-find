#include "../src/document.hpp"
#include "../src/selection.hpp"
#include "../src/progress.hpp"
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

static Block row(Id id, std::wstring text = L"enable automatic mode") {
    return makeBlock(id, /*pane*/ 1, /*revision*/ 1, std::move(text));
}

static std::vector<Hit> findHits(const std::vector<Block>& blocks, const std::wstring& query = L"automatic") {
    return DocumentIndex(blocks).find(query);
}

static void testInsertTenRowsAboveSelection() {
    std::cout << "-- insert ten matching rows above selection --\n";
    std::vector<Block> before = {row(1), row(100), row(200)};
    std::vector<Hit> hits = findHits(before);
    check(hits.size() == 3, "three matching rows exist before insertion");

    SelectionTracker tracker;
    check(tracker.select(before[1], hits[1], 2), "selected row 100 at ordinal 2");
    const SelectionKey originalKey = *tracker.key();
    const Hit originalHit = hits[1];

    std::vector<Block> after;
    for (Id id = 11; id <= 20; ++id) after.push_back(row(id));  // ten matching rows above
    after.push_back(row(1));
    after.push_back(row(100));
    after.push_back(row(200));
    const std::vector<Hit> newHits = findHits(after);
    check(newHits.size() == 13, "ten matching rows were added to the hit list");

    const Reconciliation result = tracker.reconcile(after, newHits);
    check(result.status == SelectionStatus::Preserved, "surviving provider identity is preserved");
    check(!result.removed && !tracker.removed() && tracker.highlightActive(),
          "selection remains active after insertion");
    check(result.ordinal == 12 && tracker.ordinal() == 12, "ordinal changed by ten (2 -> 12)");
    check(result.key == originalKey && *tracker.key() == originalKey,
          "stable selection key (block identity, span, context) is unchanged");
    check(tracker.key()->block == 100, "block identity stays fixed at row 100");
    check(newHits[result.ordinal - 1] == originalHit, "ordinal now points at the same hit in the new order");
}

static void testDeleteSelectedOccurrence() {
    std::cout << "-- delete selected occurrence --\n";
    std::vector<Block> before = {row(10), row(20), row(30)};
    std::vector<Hit> hits = findHits(before);
    SelectionTracker tracker;
    check(tracker.select(before[1], hits[1], 2), "selected row 20 at ordinal 2");

    std::vector<Block> after = {row(10), row(30)};  // identical labels remain
    const std::vector<Hit> afterHits = findHits(after);
    check(afterHits.size() == 2, "two identical-label rows remain after deletion");

    const Reconciliation result = tracker.reconcile(after, afterHits);
    check(result.status == SelectionStatus::Removed && result.removed,
          "removal of selected occurrence is explicitly reported");
    check(result.highlightCleared && !tracker.highlightActive(),
          "drawn highlight state is cleared on removal");
    check(tracker.removed() && !tracker.ordinal().has_value(),
          "no active ordinal remains after removal");
    check(tracker.formerOrdinal() == 2 && result.ordinal == 2,
          "former logical position is retained as the starting point");
    check(result.key.has_value() && result.key->block == 20 && tracker.key() &&
          tracker.key()->block == 20,
          "no silent substitute: key still names removed row 20, not identical rows 10 or 30");
    check(result.candidates.empty(), "removal is not reported as ambiguity");
    check(!result.message.empty(), "removal carries an explicit report message");

    ProgressSnapshot snapshot;
    snapshot.stop = StopReason::Searching;
    syncSelection(snapshot, tracker, afterHits);
    check(snapshot.confirmedHits == 2 && snapshot.selectionRemoved &&
          !snapshot.selectedOrdinal.has_value() && !snapshot.selectedHit.has_value() &&
          snapshot.selectedKey && snapshot.selectedKey->block == 20,
          "snapshot reports removed selection without selecting a remaining row");
}

static void testAmbiguityRejected() {
    std::cout << "-- reject tie/ambiguity --\n";
    {
        std::vector<Block> blocks = {row(10), row(20)};
        const std::vector<Hit> hits = findHits(blocks);
        SelectionTracker tracker;
        check(tracker.select(blocks[1], hits[1], 2), "selected row 20 at ordinal 2");
        const SelectionKey key = *tracker.key();

        std::vector<Hit> duplicated = {hits[0], hits[1], hits[1]};
        const Reconciliation result = tracker.reconcile(blocks, duplicated);
        check(result.status == SelectionStatus::Ambiguous,
              "duplicate identity hits are reported as ambiguous");
        check(result.candidates.size() == 2 && result.candidates[0] == 1 && result.candidates[1] == 2,
              "ambiguous result lists the competing reading-order indices");
        check(!result.removed && !tracker.removed() && tracker.highlightActive() &&
              tracker.ordinal() == 2 && *tracker.key() == key,
              "ambiguous tie leaves the existing selection unchanged");
    }
    {
        const std::wstring text = L"abcdefgh" L"target" L"QQQQQQQQ" L"abcdefgh" L"target" L"QQQQQQQQ";
        std::vector<Block> blocks = {row(50, text)};
        const std::vector<Hit> hits = findHits(blocks, L"target");
        check(hits.size() == 2, "two occurrences with identical left and right context exist");

        SelectionKey key = makeSelectionKey(blocks[0], hits[0]);
        key.begin = 1;
        key.end = 7;  // no hit matches exact span; both hits share identical context
        key.sourceBegin = 1;
        key.sourceEnd = 7;
        SelectionTracker tracker;
        check(tracker.select(key, 1), "selected a key whose exact span no longer exists");

        const Reconciliation result = tracker.reconcile(blocks, hits);
        check(result.status == SelectionStatus::Ambiguous && result.candidates.size() == 2,
              "context tie inside a block is rejected as ambiguous");
        check(tracker.ordinal() == 1 && tracker.highlightActive() && !tracker.removed(),
              "context tie does not guess or clear the selection");
    }
}

static void testNewEarlierHitsChangeOrdinalNotKey() {
    std::cout << "-- newly discovered earlier hits change only the ordinal --\n";
    std::vector<Block> blocks = {row(100), row(200)};
    std::vector<Hit> hits = findHits(blocks);
    SelectionTracker tracker;
    check(tracker.select(blocks[0], hits[0], 1), "selected row 100 at ordinal 1");
    const SelectionKey originalKey = *tracker.key();

    ProgressSnapshot snapshot;
    snapshot.direction = SearchDirection::Down;
    snapshot.stop = StopReason::Searching;
    snapshot.coverage.push_back({100, 400});
    syncSelection(snapshot, tracker, hits);
    check(snapshot.confirmedHits == 2 && snapshot.selectedOrdinal == 1 &&
          snapshot.selectedHit && snapshot.selectedHit->block == 100 &&
          snapshot.selectedKey && *snapshot.selectedKey == originalKey,
          "initial snapshot tracks row 100 at ordinal 1");
    const std::wstring dot = L" \u00B7 ";
    check(formatProgress(snapshot) == L"1 of 2 found" + dot + L"searching below",
          "initial display reads '1 of 2 found · searching below'");

    // Earlier hits are discovered after the selection was already active.
    std::vector<Block> expanded = {row(1), row(2), row(100), row(200)};
    const std::vector<Hit> expandedHits = findHits(expanded);
    const Reconciliation result = tracker.reconcile(expanded, expandedHits);
    check(result.status == SelectionStatus::Preserved && result.ordinal == 3,
          "active occurrence follows the new reading order (ordinal 1 -> 3)");
    check(*tracker.key() == originalKey, "active selection key is unchanged by earlier discoveries");

    syncSelection(snapshot, tracker, expandedHits);
    check(snapshot.confirmedHits == 4 && snapshot.selectedOrdinal == 3 &&
          snapshot.selectedHit && snapshot.selectedHit->block == 100 &&
          snapshot.selectedKey && *snapshot.selectedKey == originalKey,
          "snapshot ordinal changes while active occurrence id/key stay fixed");
    check(formatProgress(snapshot) == L"3 of 4 found" + dot + L"searching below",
          "display updates to '3 of 4 found · searching below'");
}

static void testProgressDisplays() {
    std::cout << "-- five progress display states --\n";
    const std::wstring dot = L" \u00B7 ";

    // 1. Eight hits known, earlier or later content may remain.
    ProgressSnapshot searching;
    searching.confirmedHits = 8;
    searching.selectedOrdinal = 3;
    searching.direction = SearchDirection::Down;
    searching.coverage.push_back({100, 400});
    searching.stop = StopReason::Searching;
    check(progressDisplay(searching) == ProgressDisplay::Searching &&
          searching.direction == SearchDirection::Down && searching.stop == StopReason::Searching &&
          searching.unread.empty() && searching.coverage.size() == 1,
          "searching snapshot keeps direction, stop reason and partial coverage");
    check(formatProgress(searching) == L"3 of 8 found" + dot + L"searching below",
          "display: '3 of 8 found · searching below'");

    // 2. Lower boundary reached from the middle; top unsearched.
    ProgressSnapshot boundary;
    boundary.confirmedHits = 8;
    boundary.selectedOrdinal = 8;
    boundary.direction = SearchDirection::Down;
    boundary.coverage.push_back({200, 400});
    boundary.stop = StopReason::BoundaryReached;
    check(progressDisplay(boundary) == ProgressDisplay::Boundary &&
          boundary.stop == StopReason::BoundaryReached && boundary.direction == SearchDirection::Down &&
          boundary.coverage.front().begin == 200 && boundary.unread.empty(),
          "boundary snapshot records downward direction, boundary stop and uncovered top");
    check(formatProgress(boundary) == L"8 found" + dot + L"top unsearched",
          "display: '8 found · top unsearched'");
    boundary.direction = SearchDirection::Up;
    check(formatProgress(boundary) == L"8 found" + dot + L"bottom unsearched",
          "upward boundary extension: '8 found · bottom unsearched'");
    boundary.direction = SearchDirection::Down;

    // 3. Traversal ended with an OCR failure region.
    ProgressSnapshot ocrFailed;
    ocrFailed.confirmedHits = 8;
    ocrFailed.selectedOrdinal = 2;
    ocrFailed.direction = SearchDirection::Down;
    ocrFailed.coverage = {{0, 300}, {340, 400}};
    ocrFailed.unread.push_back({300, 340, true, L"recognition failed"});
    ocrFailed.recognitionFailures = 1;
    ocrFailed.stop = StopReason::OcrFailure;
    check(progressDisplay(ocrFailed) == ProgressDisplay::UnreadRegion &&
          ocrFailed.stop == StopReason::OcrFailure && ocrFailed.recognitionFailures == 1 &&
          ocrFailed.unread.size() == 1 && ocrFailed.unread.front().recognitionFailure &&
          ocrFailed.unread.front().begin == 300 && ocrFailed.unread.front().end == 340,
          "OCR-failure snapshot records failure count and unread gap region");
    check(formatProgress(ocrFailed) == L"8 found" + dot + L"1 unread region",
          "display: '8 found · 1 unread region'");

    // 4. No known hit with incomplete coverage.
    ProgressSnapshot empty;
    empty.confirmedHits = 0;
    empty.direction = SearchDirection::Down;
    empty.coverage.push_back({0, 200});
    empty.unread.push_back({200, 400, false, L"unexplored"});
    empty.stop = StopReason::Searching;
    check(progressDisplay(empty) == ProgressDisplay::NoHitsIncomplete &&
          empty.confirmedHits == 0 && !empty.selectedOrdinal.has_value() &&
          empty.unread.size() == 1 && empty.stop == StopReason::Searching,
          "empty snapshot records zero hits, an unread gap and incomplete coverage");
    check(formatProgress(empty) == L"0 found in scanned area",
          "display: '0 found in scanned area'");

    // 5. Selected scope traversed and processed.
    ProgressSnapshot complete;
    complete.confirmedHits = 24;
    complete.selectedOrdinal = 3;
    complete.direction = SearchDirection::Down;
    complete.coverage.push_back({0, 900});
    complete.stop = StopReason::Complete;
    check(progressDisplay(complete) == ProgressDisplay::Complete &&
          complete.stop == StopReason::Complete && complete.unread.empty() &&
          complete.recognitionFailures == 0 &&
          complete.coverage.front() == CoverageInterval{0, 900},
          "complete snapshot records full coverage and complete stop reason");
    check(formatProgress(complete) == L"3 of 24" + dot + L"scan complete",
          "display: '3 of 24 · scan complete'");

    // Extension: stopped/paused/no-movement endings remain distinct from complete.
    ProgressSnapshot stopped = searching;
    stopped.stop = StopReason::UserStopped;
    check(progressDisplay(stopped) == ProgressDisplay::Stopped &&
          formatProgress(stopped) == L"3 of 8 found" + dot + L"stopped",
          "user-stop extension: '3 of 8 found · stopped'");
    ProgressSnapshot paused = searching;
    paused.stop = StopReason::TimeBudget;
    check(progressDisplay(paused) == ProgressDisplay::Paused &&
          formatProgress(paused) == L"3 of 8 found" + dot + L"paused",
          "time-budget extension: '3 of 8 found · paused'");
    ProgressSnapshot stuck = searching;
    stuck.stop = StopReason::NoMovement;
    check(progressDisplay(stuck) == ProgressDisplay::NoMovement &&
          formatProgress(stuck) == L"8 found" + dot + L"no further movement detected",
          "stationary extension: '8 found · no further movement detected'");
}

int main() {
    testInsertTenRowsAboveSelection();
    testDeleteSelectedOccurrence();
    testAmbiguityRejected();
    testNewEarlierHitsChangeOrdinalNotKey();
    testProgressDisplays();

    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) {
        std::cout << failures << " FAILED\n";
        return 1;
    }
    std::cout << "ALL PASS\n";
    return 0;
}
