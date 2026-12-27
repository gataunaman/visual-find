// Live wiring checks for P2 feature 23: stable selection reconciliation over document re-reads
// (row insertion/removal) using the same DocumentIndex + SelectionTracker path as src/app.cpp.
#include "../src/document.hpp"
#include "../src/selection.hpp"
#include "../src/reveal.hpp"
#include <iostream>
#include <string>
#include <vector>

using namespace vf;

static int failures = 0;
static int total = 0;

static void check(bool condition, const std::string& name) {
    ++total;
    if (condition) std::cout << "PASS " << name << '\n';
    else { ++failures; std::cout << "FAIL " << name << '\n'; }
}

static Block row(Id id, const std::wstring& text = L"enable automatic mode") {
    return makeBlock(id, /*pane*/ 1, /*revision*/ 1, text);
}

// Mirrors Application::applyDocumentResult: reconcile the stored key against a new document
// revision and choose the navigator selection. Returns the reconciliation result.
static Reconciliation applyDocumentResult(std::vector<Block> blocks, const std::wstring& query,
                                          SelectionTracker& tracker, Navigator& navigator,
                                          std::vector<Hit>& hits, bool& highlightCleared) {
    DocumentIndex index(blocks);
    hits = index.find(query);
    const auto result = tracker.reconcile(index.blocks(), hits);
    highlightCleared = tracker.removed();
    if (hits.empty()) {
        navigator.setHits({});
    } else if (result.status == SelectionStatus::Preserved || result.status == SelectionStatus::Remapped) {
        navigator.setHits(hits, std::min(result.ordinal - 1, hits.size() - 1), true);
    } else {
        const std::size_t former = tracker.formerOrdinal();
        navigator.setHits(hits, std::min(former ? former - 1 : 0, hits.size() - 1), true);
    }
    return result;
}

static void testInsertTenRowsAboveSelection() {
    std::cout << "-- live re-read: insert ten matching rows above selection --\n";
    std::vector<Block> before = {row(1), row(100), row(200)};
    DocumentIndex initial(before);
    auto hits = initial.find(L"automatic");
    Navigator navigator;
    navigator.setHits(hits);
    SelectionTracker tracker;
    check(tracker.select(initial.blocks()[1], hits[1], 2), "selected row 100 at ordinal 2");

    std::vector<Block> after;
    for (Id id = 11; id <= 20; ++id) after.push_back(row(id));
    after.push_back(row(1)); after.push_back(row(100)); after.push_back(row(200));
    bool cleared = true;
    auto result = applyDocumentResult(after, L"automatic", tracker, navigator, hits, cleared);
    check(result.status == SelectionStatus::Preserved, "re-read preserves surviving row identity");
    check(result.ordinal == 12, "ordinal changed by ten after row insertion");
    check(navigator.selectedIndex() == 11, "navigator follows the same occurrence");
    check(navigator.selected() && navigator.selected()->block == 100, "block identity stays row 100");
    check(!cleared && tracker.highlightActive(), "highlight remains active after insertion");
}

static void testRemovedSelectedRowClearsHighlight() {
    std::cout << "-- live re-read: remove selected row --\n";
    std::vector<Block> before = {row(10), row(20), row(30)};
    DocumentIndex initial(before);
    auto hits = initial.find(L"automatic");
    Navigator navigator;
    navigator.setHits(hits);
    SelectionTracker tracker;
    check(tracker.select(initial.blocks()[1], hits[1], 2), "selected row 20 at ordinal 2");

    std::vector<Block> after = {row(10), row(30)};
    bool cleared = false;
    auto result = applyDocumentResult(after, L"automatic", tracker, navigator, hits, cleared);
    check(result.status == SelectionStatus::Removed && result.removed,
          "re-read reports selected occurrence removed");
    check(cleared && !tracker.highlightActive(), "drawn highlight is cleared on removal");
    check(navigator.selected() && navigator.selected()->block == 30,
          "former logical position is retained without substituting an identical-label hit");
    check(navigator.selected() && navigator.selected()->block != 20,
          "removed row is not resurrected");
}

static void testEditedBlockReportsRemovalWithoutGuessing() {
    std::cout << "-- live re-read: context-changing edit reports removal instead of guessing --\n";
    std::vector<Block> before = {row(1, L"alpha target omega")};
    DocumentIndex initial(before);
    auto hits = initial.find(L"target");
    Navigator navigator;
    navigator.setHits(hits);
    SelectionTracker tracker;
    check(tracker.select(initial.blocks()[0], hits[0], 1), "selected target in block 1");

    std::vector<Block> after = {row(1, L"prefix alpha target omega")};
    bool cleared = false;
    auto result = applyDocumentResult(after, L"target", tracker, navigator, hits, cleared);
    check(result.status == SelectionStatus::Removed, "ambiguous edit does not guess another hit");
    check(cleared, "removed selection clears the drawn highlight");
    check(navigator.selected() && navigator.selected()->begin == 13,
          "the new hit at the former logical position is not drawn as selected");
}

int main() {
    testInsertTenRowsAboveSelection();
    testRemovedSelectedRowClearsHighlight();
    testEditedBlockReportsRemovalWithoutGuessing();
    std::cout << (failures ? "FAILED " : "OK ") << (total - failures) << "/" << total
              << " checks\n";
    return failures ? 1 : 0;
}
