#include "../src/fuzzy.hpp"
#include "../src/reading_order.hpp"
#include "../src/scheduler.hpp"
#include "../src/selection_sync.hpp"
#include <algorithm>
#include <iostream>
#include <optional>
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
// Feature 23 - preserve the selected occurrence (live reconciliation harness)
// ---------------------------------------------------------------------------------------------

static Block row(Id id, std::wstring text = L"enable automatic mode") {
    return makeBlock(id, /*pane*/ 1, /*revision*/ 1, std::move(text));
}

static void testSelectionSyncInsertTenAndDelete() {
    std::cout << "-- feature 23: insert ten matching rows above selection, then delete it --\n";
    SelectionSync sync;
    const SelectionUpdate opened = sync.open({row(1), row(100), row(200)}, L"automatic");
    check(opened.status == SelectionStatus::None && opened.hitCount == 3 && sync.hits().size() == 3,
          "three matching rows exist before insertion and no selection is active");
    check(sync.selectOrdinal(2), "selected row 100 at ordinal 2");
    const SelectionKey originalKey = *sync.tracker().key();
    check(originalKey.block == 100 && sync.tracker().ordinal() == std::optional<std::size_t>(2) &&
          sync.tracker().highlightActive(),
          "row 100 is selected with an active highlight at ordinal 2");

    std::vector<Block> inserted;
    for (Id id = 11; id <= 20; ++id) inserted.push_back(row(id));  // ten matching rows above
    const SelectionUpdate afterInsert = sync.insertRows(1, inserted);
    check(afterInsert.status == SelectionStatus::Preserved && !afterInsert.removed &&
          !afterInsert.ambiguous && !afterInsert.highlightCleared,
          "surviving provider identity is preserved after ten rows are inserted above");
    check(afterInsert.currentOrdinal == std::optional<std::size_t>(12) &&
          afterInsert.ordinal == 12 && afterInsert.moved,
          "ordinal changes by ten (2 -> 12)");
    check(afterInsert.key && *afterInsert.key == originalKey && afterInsert.key->block == 100,
          "row identity (block 100, span and context) stays fixed");
    check(afterInsert.highlightVisible && sync.tracker().highlightActive(),
          "highlight stays drawn after the insertion");
    check(afterInsert.hitCount == 13 && sync.hits()[11].block == 100 &&
          sync.hits()[11].begin == originalKey.begin && sync.hits()[11].end == originalKey.end,
          "ordinal 12 now points at the same row 100 hit in the new order");
    check(afterInsert.message.find(L"preserved") != std::wstring::npos,
          "UI status reports the preserved selection at its new ordinal");

    // Delete the selected row; identical matching rows remain in the document.
    const SelectionUpdate afterDelete = sync.removeBlock(100);
    check(afterDelete.status == SelectionStatus::Removed && afterDelete.removed &&
          !afterDelete.ambiguous,
          "deleting the selected row is explicitly reported as removal");
    check(!afterDelete.highlightVisible && afterDelete.highlightCleared &&
          !sync.tracker().highlightActive(),
          "drawn highlight is cleared on removal");
    check(!afterDelete.currentOrdinal.has_value() && afterDelete.ordinal == 12 &&
          afterDelete.formerOrdinal == 12,
          "former logical position (12) is retained as the starting point for the next command");
    check(afterDelete.key && afterDelete.key->block == 100 && afterDelete.hitCount == 12 &&
          afterDelete.key->begin == originalKey.begin,
          "selection key still names removed row 100 and no remaining row is substituted");
    const bool rowGone = std::none_of(sync.hits().begin(), sync.hits().end(),
                                      [](const Hit& hit) { return hit.block == 100; });
    check(rowGone, "hit list no longer contains row 100 while identical rows remain");
    check(afterDelete.message.find(L"removed") != std::wstring::npos &&
          afterDelete.message.find(L"highlight cleared") != std::wstring::npos,
          "UI message reports the removal and cleared highlight");
    check(sync.tracker().removed() && !sync.tracker().ordinal().has_value() &&
          sync.tracker().formerOrdinal() == 12,
          "tracker keeps no active ordinal and retains the former position");
    const SelectionUpdate again = sync.reconcile();
    check(again.status == SelectionStatus::Removed && again.ordinal == 12 &&
          again.highlightCleared && !again.highlightVisible,
          "a follow-up reconcile keeps the removal and former logical position");
    (void)originalKey;
}

static void testSelectionSyncRereadTiesAndEdits() {
    std::cout << "-- feature 23: re-read, remap, ties and range edits --\n";
    SelectionSync sync;
    const Block original = row(7, L"abcdefghijklmnop target tail");
    sync.open({original, row(8, L"other target tail")}, L"target");
    check(sync.hits().size() == 2 && sync.selectOrdinal(1),
          "two target hits in the initial read and the first is selected");
    const SelectionKey key = *sync.tracker().key();

    // Re-read with text inserted far to the left, outside the 8-character context window.
    const Block edited = row(7, L"prefix added abcdefghijklmnop target tail");
    const SelectionUpdate remapped = sync.reread({edited, row(8, L"other target tail")});
    check(remapped.status == SelectionStatus::Remapped && !remapped.removed &&
          remapped.highlightVisible && !remapped.highlightCleared,
          "a known edit remaps the selection by unique nearby context and keeps the highlight");
    check(remapped.ordinal == 1 && !remapped.moved && remapped.key &&
          remapped.key->block == 7 && remapped.key->begin != key.begin &&
          remapped.key->leftContext == key.leftContext,
          "remapped key follows the shifted span in the same block with the same context");
    check(remapped.message.find(L"remapped") != std::wstring::npos,
          "UI status reports the remapped selection");

    // Tie: duplicate hit identities are ambiguous and leave the selection unchanged.
    const std::vector<Block> editedBlocks = sync.blocks();
    std::vector<Hit> duplicated = sync.hits();
    duplicated.push_back(sync.hits()[0]);
    const SelectionUpdate tie = sync.reread(editedBlocks, duplicated);
    check(tie.status == SelectionStatus::Ambiguous && tie.ambiguous && !tie.removed,
          "duplicate identities are rejected as ambiguous");
    check(tie.highlightVisible && !tie.highlightCleared &&
          tie.currentOrdinal == std::optional<std::size_t>(1),
          "ambiguous tie leaves the selection, ordinal and highlight unchanged");
    check(tie.candidates.size() == 2 && tie.candidates[0] == 0 && tie.candidates[1] == 2,
          "tie lists the competing zero-based reading-order indices");
    check(!tie.message.empty() && !tie.excerpts.empty(),
          "ambiguous tie carries an explicit report and excerpts");

    // Insert below / remove above keeps the row identity while the ordinal follows reading order.
    SelectionSync second;
    second.open({row(1), row(100), row(200)}, L"automatic");
    check(second.selectOrdinal(2), "selected row 100 at ordinal 2");
    const SelectionUpdate insertedBelow = second.insertRows(3, {row(300)});
    check(insertedBelow.status == SelectionStatus::Preserved && insertedBelow.ordinal == 2 &&
          !insertedBelow.moved && insertedBelow.key && insertedBelow.key->block == 100,
          "inserting a row below keeps ordinal and row identity");
    const SelectionUpdate removedAbove = second.removeBlock(1);
    check(removedAbove.status == SelectionStatus::Preserved && removedAbove.ordinal == 1 &&
          removedAbove.moved && removedAbove.key && removedAbove.key->block == 100,
          "removing a row above shifts ordinal 2 -> 1 while row 100 stays selected");

    // Empty state, rejected ordinals and explicit clear.
    SelectionSync empty;
    const SelectionUpdate none = empty.open({row(1)}, L"automatic");
    check(none.status == SelectionStatus::None && !none.highlightVisible &&
          !none.currentOrdinal.has_value() && !none.message.empty(),
          "opening with no selection produces a None UI status");
    check(!empty.selectOrdinal(0) && !empty.selectOrdinal(5),
          "out-of-range ordinals are rejected");
    check(empty.selectOrdinal(1), "valid ordinal selects");
    empty.clearSelection();
    const SelectionUpdate cleared = empty.reconcile();
    check(cleared.status == SelectionStatus::None && !cleared.highlightVisible &&
          !cleared.key.has_value() && !cleared.currentOrdinal.has_value(),
          "cleared selection reconciles to None with no highlight");
    check(selectionStatusLabel(SelectionStatus::Removed) == L"removed" &&
          selectionStatusLabel(SelectionStatus::Preserved) == L"preserved",
          "status labels expose the UI state names");
}

// ---------------------------------------------------------------------------------------------
// Feature 24 - OCR-aware matching (fuzzy.hpp)
// ---------------------------------------------------------------------------------------------

static Block ocrBlock(Id id, std::wstring text) {
    return makeBlock(id, 1, 1, std::move(text), {VisualRef{1, id, 0, 0, 10, 10}});
}

static Block providerBlock(Id id, std::wstring text) {
    return makeBlock(id, 1, 1, std::move(text), {RangeRef{1, id, 1}});
}

static void testFuzzyDistance() {
    std::cout << "-- feature 24: bounded weighted edit distance --\n";
    const FuzzyOptions options;
    check(weightedEditDistance(L"computer", L"cornputer", options) == 4,
          "two-to-one rn <-> m costs 4 (computer vs cornputer)");
    check(weightedEditDistance(L"cornputer", L"computer", options) == 4,
          "two-to-one transition is symmetric");
    check(weightedEditDistance(L"modern", L"modem", options) == 4 &&
          weightedEditDistance(L"modem", L"modern", options) == 4,
          "modern <-> modem costs 4 in both directions");
    check(weightedEditDistance(L"computerized", L"cornputerized", options) == 4,
          "three retained rows evaluate two-to-one transitions in longer words");
    check(weightedEditDistance(L"computer", L"xomputer", options) == 10,
          "an arbitrary one-letter substitution costs 10");
    check(weightedEditDistance(L"office", L"0ffice", options) == 3 &&
          weightedEditDistance(L"0ffice", L"office", options) == 3,
          "visual O <-> 0 substitution costs 3 in both directions");
    check(weightedEditDistance(L"computer", L"c0mputer", options) == 3,
          "visual 0 <-> o substitution costs 3");
    check(weightedEditDistance(L"looking", L"l00king", options) == 6,
          "two visual substitutions cost 6, above the starting budget of 4");
    check(weightedEditDistance(L"computer", L"c0rnputer", options) == 7,
          "a visual substitution plus a two-to-one transition costs 7, above the starting budget of 4");
    check(weightedEditDistance(L"hello", L"h3llo", options) == 10,
          "a non-confusable substitution stays an ordinary edit");
    check(weightedEditDistance(L"abc", L"", options) == 30 &&
          weightedEditDistance(L"", L"abc", options) == 30,
          "empty prefixes use insertion/deletion costs");
    check(weightedEditDistance(L"computer", L"cornputer", options, 4) == 4 &&
          weightedEditDistance(L"computer", L"xomputer", options, 4) == 5,
          "bounded DP clamps costs above the budget to budget + 1");
    const FuzzyEditDetail gained = weightedEditDetailed(L"computer", L"cornputer", options, 4);
    check(gained.cost == 4 && gained.twoToOne && gained.candidateGainedRn,
          "detail records pattern m -> candidate rn");
    const FuzzyEditDetail lost = weightedEditDetailed(L"modern", L"modem", options, 4);
    check(lost.cost == 4 && lost.twoToOne && !lost.candidateGainedRn,
          "detail records pattern rn -> candidate m");
    const FuzzyEditDetail visual = weightedEditDetailed(L"c0mputer", L"computer", options, 4);
    check(visual.cost == 3 && !visual.twoToOne,
          "a visual substitution does not set the two-to-one flag");
    check(fuzzyMaxLengthDelta(options) == 1,
          "candidate filtering allows the length difference of a two-to-one substitution");
}

struct FixtureBlocks {
    std::vector<Block> blocks;
    Id indexOf(Id id) const {
        for (std::size_t i = 0; i < blocks.size(); ++i) if (blocks[i].id == id) return static_cast<Id>(i);
        return 0xFFFFFFFFu;
    }
};

static FixtureBlocks makeFuzzyFixture() {
    FixtureBlocks fixture;
    fixture.blocks = {
        ocrBlock(1, L"modern design"),        // genuine "modern"
        ocrBlock(2, L"modem settings"),       // genuine "modem"
        ocrBlock(3, L"computer setup"),       // exact "computer"
        ocrBlock(4, L"cornputer"),            // OCR split, true variant of "computer"
        ocrBlock(5, L"c0mputer"),             // visual substitution, true variant
        ocrBlock(6, L"xomputer"),             // arbitrary typo, must not match
        ocrBlock(7, L"c0rnputer"),            // visual substitution + rn split, over budget
        ocrBlock(8, L"m0d"),                  // short string, exact only by default
        ocrBlock(9, L"inv-2o24"),             // identifier, exact only by default
        ocrBlock(10, L"total 1o0.00 due"),    // numeric amount, exact only by default
        providerBlock(20, L"modern"),         // provider spelling stays exact
        providerBlock(21, L"modem"),
        providerBlock(22, L"cornputer"),
        providerBlock(23, L"c0mputer"),
        providerBlock(24, L"computer exact provider"),
    };
    return fixture;
}

static std::size_t countFuzzy(const std::vector<FuzzyMatch>& matches, Id blockId,
                              FuzzyMatchKind kind, bool ambiguous) {
    std::size_t count = 0;
    for (const FuzzyMatch& match : matches)
        if (match.block == blockId && match.kind == kind && match.ambiguousVariant == ambiguous)
            ++count;
    return count;
}

static void testFuzzyFixtureRankingAndAccuracy() {
    std::cout << "-- feature 24: modern/modem fixture, ranking, added true matches and false positives --\n";
    const FixtureBlocks fixture = makeFuzzyFixture();

    // Query "modern": genuine "modern" is exact and ranked first; genuine "modem" is an ambiguous
    // variant (false positive for "modern"), flagged separately.
    {
        const std::vector<FuzzyMatch> matches = searchFuzzy(fixture.blocks, L"modern");
        std::size_t exactTrue = 0, addedTrue = 0, addedFalse = 0, ambiguous = 0;
        for (const FuzzyMatch& match : matches) {
            if (match.kind == FuzzyMatchKind::Exact) {
                if (match.block == 1 || match.block == 20) ++exactTrue;
            } else if (match.ambiguousVariant) {
                ++ambiguous;
                ++addedFalse;
            } else if (match.block == 2) {
                ++addedTrue;
            } else {
                ++addedFalse;
            }
        }
        std::cout << "  query 'modern': exact=" << matches.size() << " exactTrue=" << exactTrue
                  << " addedTrue=" << addedTrue << " addedFalsePositives=" << addedFalse
                  << " ambiguous=" << ambiguous << '\n';
        check(matches.size() == 3, "query 'modern' returns two exact matches plus one ambiguous variant");
        check(matches.size() == 3 && matches[0].kind == FuzzyMatchKind::Exact &&
              matches[0].block == 1 && matches[1].kind == FuzzyMatchKind::Exact &&
              matches[1].block == 20,
              "exact 'modern' matches rank first in document order");
        check(matches.size() == 3 && matches[2].kind == FuzzyMatchKind::Approximate &&
              matches[2].block == 2 && matches[2].ambiguousVariant && matches[2].rankTier == 2 &&
              matches[2].cost == 4 && matches[2].matched == L"modem",
              "genuine 'modem' is marked as an ambiguous variant of 'modern' and ranked last");
        check(exactTrue == 2 && addedTrue == 0 && addedFalse == 1 && ambiguous == 1,
              "query 'modern' measures 2 exact true, 0 added true, 1 added false positive (ambiguous)");
        const FuzzyGrouping grouping = groupFuzzyMatches(matches);
        check(grouping.exact.size() == 2 && grouping.ocrVariants.empty() &&
              grouping.ambiguousVariants.size() == 1,
              "grouping lists exact results and ambiguous variants separately");
    }

    // Query "modem": genuine "modem" is exact and ranked first; "modern" is an ambiguous variant.
    {
        const std::vector<FuzzyMatch> matches = searchFuzzy(fixture.blocks, L"modem");
        std::size_t exactTrue = 0, addedTrue = 0, addedFalse = 0, ambiguous = 0;
        for (const FuzzyMatch& match : matches) {
            if (match.kind == FuzzyMatchKind::Exact) {
                if (match.block == 2 || match.block == 21) ++exactTrue;
            } else if (match.ambiguousVariant) {
                ++ambiguous;
                ++addedFalse;
            } else {
                ++addedTrue;
            }
        }
        std::cout << "  query 'modem': results=" << matches.size() << " exactTrue=" << exactTrue
                  << " addedTrue=" << addedTrue << " addedFalsePositives=" << addedFalse
                  << " ambiguous=" << ambiguous << '\n';
        check(matches.size() == 3 && matches[0].kind == FuzzyMatchKind::Exact &&
              matches[0].block == 2 && matches[1].kind == FuzzyMatchKind::Exact &&
              matches[1].block == 21,
              "query 'modem' ranks the exact spelling first");
        check(matches.size() == 3 && matches[2].block == 1 &&
              matches[2].ambiguousVariant && matches[2].matched == L"modern" &&
              matches[2].cost == 4,
              "genuine 'modern' is marked as an ambiguous variant of 'modem'");
        check(exactTrue == 2 && addedTrue == 0 && addedFalse == 1 && ambiguous == 1,
              "query 'modem' measures 2 exact true, 0 added true, 1 added false positive (ambiguous)");
    }

    // Query "computer": exact first, then true OCR variants; the arbitrary typo is rejected.
    {
        const std::vector<FuzzyMatch> matches = searchFuzzy(fixture.blocks, L"computer");
        std::size_t exactTrue = 0, addedTrue = 0, addedFalse = 0, ambiguous = 0;
        for (const FuzzyMatch& match : matches) {
            if (match.kind == FuzzyMatchKind::Exact && (match.block == 3 || match.block == 24))
                ++exactTrue;
            else if (match.kind == FuzzyMatchKind::Approximate) {
                if (match.ambiguousVariant) ++ambiguous;
                if (match.block == 4 || match.block == 5) ++addedTrue;
                else ++addedFalse;
            }
        }
        std::cout << "  query 'computer': results=" << matches.size() << " exactTrue=" << exactTrue
                  << " addedTrue=" << addedTrue << " addedFalsePositives=" << addedFalse
                  << " ambiguous=" << ambiguous << '\n';
        check(matches.size() == 4 && matches[0].block == 3 && matches[0].kind == FuzzyMatchKind::Exact &&
              matches[1].block == 24 && matches[1].kind == FuzzyMatchKind::Exact,
              "query 'computer' returns the two exact matches first");
        check(matches.size() == 4 && matches[2].block == 5 && matches[2].cost == 3 &&
              !matches[2].ambiguousVariant && matches[2].kind == FuzzyMatchKind::Approximate &&
              matches[3].block == 4 && matches[3].cost == 4 && !matches[3].ambiguousVariant,
              "OCR variants follow ranked by cost ('c0mputer' 3, 'cornputer' 4) and are not ambiguous");
        check(exactTrue == 2 && addedTrue == 2 && addedFalse == 0 && ambiguous == 0,
              "query 'computer' measures 2 exact, 2 added true matches, 0 false positives");
        check(countFuzzy(matches, 6, FuzzyMatchKind::Approximate, false) == 0 &&
              countFuzzy(matches, 7, FuzzyMatchKind::Approximate, false) == 0,
              "arbitrary typo (cost 10) and combined visual+two-to-one variant (cost 7) are rejected");
        check(countFuzzy(matches, 22, FuzzyMatchKind::Approximate, false) == 0 &&
              countFuzzy(matches, 23, FuzzyMatchKind::Approximate, false) == 0,
              "provider-derived text stays exact unless general fuzzy is requested");
    }

    // Explicit general fuzzy approximates provider text too.
    {
        FuzzyOptions general;
        general.generalFuzzy = true;
        const std::vector<FuzzyMatch> matches = searchFuzzy(fixture.blocks, L"computer", general);
        std::size_t providerApprox = 0;
        for (const FuzzyMatch& match : matches)
            if (match.kind == FuzzyMatchKind::Approximate && match.origin == MatchOrigin::Provider)
                ++providerApprox;
        check(matches.size() == 6 && providerApprox == 2,
              "explicit general fuzzy adds the two provider variants (blocks 22 and 23)");
        const bool providerVariantOk =
            !matches.empty() && matches.back().block == 22 && matches.back().origin == MatchOrigin::Provider &&
            matches.back().cost == 4 && matches.back().matched == L"cornputer" &&
            matches.back().sourceText == L"cornputer";
        check(providerVariantOk, "provider variant keeps the provider spelling and cost 4");
    }

    // Short strings, identifiers and numeric amounts stay exact unless explicitly relaxed.
    {
        const std::vector<FuzzyMatch> shortDefault = searchFuzzy(fixture.blocks, L"mod");
        check(countFuzzy(shortDefault, 8, FuzzyMatchKind::Approximate, false) == 0 &&
              shortDefault.size() == 4 && shortDefault[0].kind == FuzzyMatchKind::Exact,
              "short query 'mod' is exact-only by default (matching 'modern'/'modem' spellings, not 'm0d')");
        FuzzyOptions relaxed;
        relaxed.relaxExactTokens = true;
        const std::vector<FuzzyMatch> shortRelaxed = searchFuzzy(fixture.blocks, L"mod", relaxed);
        check(countFuzzy(shortRelaxed, 8, FuzzyMatchKind::Approximate, false) == 1,
              "explicit opt-in lets the short variant 'm0d' match");

        const std::vector<FuzzyMatch> idDefault = searchFuzzy(fixture.blocks, L"inv-2024");
        check(idDefault.empty(),
              "identifier query 'inv-2024' stays exact by default (no match for 'inv-2o24')");
        const std::vector<FuzzyMatch> idRelaxed = searchFuzzy(fixture.blocks, L"inv-2024", relaxed);
        check(idRelaxed.size() == 1 && idRelaxed[0].block == 9 && idRelaxed[0].cost == 3 &&
              idRelaxed[0].matched == L"inv-2o24" && !idRelaxed[0].ambiguousVariant,
              "explicit opt-in matches the identifier variant once at cost 3");

        const std::vector<FuzzyMatch> amountDefault = searchFuzzy(fixture.blocks, L"100.00");
        check(amountDefault.empty(),
              "numeric amount '100.00' stays exact by default (no match for '1o0.00')");
        const std::vector<FuzzyMatch> amountRelaxed = searchFuzzy(fixture.blocks, L"100.00", relaxed);
        check(amountRelaxed.size() == 1 && amountRelaxed[0].block == 10 &&
              amountRelaxed[0].cost == 3 && amountRelaxed[0].matched == L"1o0.00",
              "explicit opt-in matches the numeric amount variant at cost 3");
    }

    // Exact source-span mapping, including through an NFKC ligature expansion.
    {
        const Block expanded = ocrBlock(30, L"\uFB01 cornputer");
        const std::vector<FuzzyMatch> matches = searchFuzzy({expanded}, L"computer");
        check(matches.size() == 1 && matches[0].kind == FuzzyMatchKind::Approximate &&
              matches[0].cost == 4 && matches[0].matched == L"cornputer",
              "approximate match found inside a block with expanded source text");
        check(matches.size() == 1 && matches[0].sourceText == L"cornputer" &&
              matches[0].sourceBegin == 2 && matches[0].sourceEnd == 11,
              "match maps back to the original source span after an expanded ligature");
        check(matches.size() == 1 && expanded.original.substr(matches[0].sourceBegin,
                                                             matches[0].sourceEnd - matches[0].sourceBegin) == L"cornputer",
              "source span indexes the original block text for highlighting");
        const std::vector<FuzzyMatch> typo = searchFuzzy({ocrBlock(40, L"xomputer")}, L"computer");
        check(typo.empty(), "an arbitrary one-letter typo is not returned as a fuzzy match");
        const Block mixed = ocrBlock(41, L"computer cornputer");
        const std::vector<FuzzyMatch> ranked = searchFuzzy({mixed}, L"computer");
        check(ranked.size() == 2 && ranked[0].kind == FuzzyMatchKind::Exact &&
              ranked[0].begin == 0 && ranked[1].kind == FuzzyMatchKind::Approximate &&
              ranked[1].begin == 9,
              "exact occurrence in the same block ranks ahead of the approximate occurrence");
    }
}

// ---------------------------------------------------------------------------------------------
// Feature 25 - reading order and phrase boundaries (reading_order.hpp)
// ---------------------------------------------------------------------------------------------

static ReadingWord rword(std::wstring text, double x, double y, double w, double h = 20.0) {
    ReadingWord word;
    word.text = std::move(text);
    word.bounds = {x, y, w, h};
    return word;
}

static void testReadingLineGrouping() {
    std::cout << "-- feature 25: line grouping by vertical overlap and baseline distance --\n";
    std::vector<ReadingWord> words = {
        rword(L"alpha", 10, 100, 50, 20),
        rword(L"beta", 70, 104, 45, 18),   // slightly lower baseline, overlapping
        rword(L"gamma", 10, 136, 55, 20),  // next baseline
        rword(L"delta", 70, 137, 50, 20),
    };
    const ReadingLayout layout = buildReadingLayout(words);
    check(layout.medianTextHeight == 20.0, "median text height is 20");
    check(layout.lines.size() == 2, "baseline-offset words cluster into two lines");
    check(layout.lines.size() == 2 && layout.lines[0].words.size() == 2 &&
          layout.lines[0].text == L"alpha beta",
          "words near the same baseline join the first line in x order");
    check(layout.lines.size() == 2 && layout.lines[1].text == L"gamma delta",
          "a clearly lower baseline starts the next line");
    check(layout.links.size() == 1 && layout.links[0].kind == LineJoinKind::SoftWrap,
          "tight single-column lines form a soft wrap link");
}

static std::vector<ReadingWord> makeColumnFixture(bool wrappedLeft) {
    // Full-width heading spans both columns; visual rows carry left and right column words.
    std::vector<ReadingWord> words = {
        rword(L"performance", 20, 0, 400, 24),  // 0: full-width heading (auto-detected)
        // visual row 1
        rword(L"the", 20, 40, 30),             // 1
        rword(L"kinetic", 55, 40, 60),         // 2: end of left-column line
        rword(L"energy", 260, 40, 55),         // 3: start of right-column line
        rword(L"output", 320, 40, 55),         // 4
        // visual row 2
        rword(wrappedLeft ? L"energy" : L"motion", 20, 70, 55),  // 5
        rword(wrappedLeft ? L"of" : L"stored", 80, 70, 55),      // 6
        rword(L"values", 260, 70, 55),         // 7
        rword(L"below", 320, 70, 50),          // 8
        // visual row 3
        rword(L"in", 20, 100, 20),             // 9
        rword(L"flywheel", 45, 100, 70),       // 10
        rword(L"speed", 260, 100, 50),         // 11
        rword(L"notes", 315, 100, 45),         // 12
    };
    return words;
}

static void testReadingOrderColumnsAndWrap() {
    std::cout << "-- feature 25: cross-column phrase rejected, wrapped left-column phrase accepted --\n";
    // "kinetic" ends a left-column line; "energy" starts the right column.
    const std::vector<ReadingWord> rejectedWords = makeColumnFixture(false);
    const ReadingLayout rejectedLayout = buildReadingLayout(rejectedWords);
    check(rejectedLayout.gutters.size() == 1 && rejectedLayout.columnCount == 2,
          "persistent gutter across three lines splits the layout into two columns");
    check(!rejectedLayout.gutters.empty() && rejectedLayout.gutters[0].left > 110 &&
          rejectedLayout.gutters[0].right < 265 &&
          rejectedLayout.gutters[0].supportingLines == 3,
          "gutter sits between the columns with three supporting lines");
    check(rejectedLayout.headings.size() == 1 &&
          rejectedLayout.lines[rejectedLayout.headings[0]].heading &&
          rejectedLayout.lines[rejectedLayout.headings[0]].fullWidth &&
          rejectedLayout.lines[rejectedLayout.headings[0]].text == L"performance",
          "full-width heading is tracked separately");
    check(rejectedLayout.lines.size() == 7, "one heading plus three lines per column");
    check(rejectedLayout.lines.size() == 7 && rejectedLayout.lines[0].text == L"performance" &&
          rejectedLayout.lines[1].text == L"the kinetic" &&
          rejectedLayout.lines[2].text == L"motion stored" &&
          rejectedLayout.lines[3].text == L"in flywheel",
          "left column lines are read top to bottom after the heading");
    check(rejectedLayout.lines.size() == 7 && rejectedLayout.lines[4].text == L"energy output" &&
          rejectedLayout.lines[5].text == L"values below" &&
          rejectedLayout.lines[6].text == L"speed notes",
          "right column lines follow the left column");
    check(rejectedLayout.links.size() == 6 &&
          rejectedLayout.links[0].kind == LineJoinKind::Hard &&
          rejectedLayout.links[3].kind == LineJoinKind::Hard,
          "heading and column boundaries are hard phrase boundaries");
    check(rejectedLayout.links.size() == 6 &&
          rejectedLayout.links[1].kind == LineJoinKind::SoftWrap &&
          rejectedLayout.links[2].kind == LineJoinKind::SoftWrap &&
          rejectedLayout.links[4].kind == LineJoinKind::SoftWrap &&
          rejectedLayout.links[5].kind == LineJoinKind::SoftWrap,
          "tight wrapped lines inside one column are soft breaks");
    const std::vector<PhraseHit> rejected =
        findPhrases(rejectedLayout, rejectedWords, L"kinetic energy");
    check(rejected.empty(),
          "phrase across left-column line end and right-column line start is rejected");
    check(findPhrases(rejectedLayout, rejectedWords, L"energy output").size() == 1,
          "a phrase inside the right column still matches its own line");

    // Same layout, but the left column really wraps onto a line starting with "energy".
    const std::vector<ReadingWord> wrappedWords = makeColumnFixture(true);
    const ReadingLayout wrappedLayout = buildReadingLayout(wrappedWords);
    const std::vector<PhraseHit> accepted =
        findPhrases(wrappedLayout, wrappedWords, L"kinetic energy");
    check(accepted.size() == 1, "phrase across a real wrapped line in the left column is accepted once");
    if (accepted.size() == 1) {
        const PhraseHit& hit = accepted[0];
        check(hit.pieces.size() == 2 && hit.spansSoftBreak && hit.beginLine == 1 &&
              hit.endLine == 2,
              "wrapped phrase yields two pieces across lines 1 -> 2 with a soft break");
        check(hit.pieces[0].text == L"kinetic" && hit.pieces[1].text == L"energy" &&
              hit.literal == L"kinetic energy" && hit.joined == L"kinetic energy" &&
              !hit.joinedHyphen,
              "soft break matches a single space between the two lines");
        check(hit.pieces[0].rect == wrappedWords[2].bounds &&
              hit.pieces[1].rect == wrappedWords[5].bounds &&
              !(hit.pieces[0].rect == hit.pieces[1].rect),
              "each line gets its own rectangle matching its source word box");
        check(hit.pieces[0].words.size() == 1 && hit.pieces[0].words[0] == 2 &&
              hit.pieces[1].words.size() == 1 && hit.pieces[1].words[0] == 5,
              "pieces preserve the original word indices");
        check(wrappedLayout.lines[1].column == 0 && wrappedLayout.lines[2].column == 0 &&
              wrappedLayout.lines[4].column == 1,
              "both pieces are in the left column, not the right column");
    }
    const std::vector<PhraseHit> withRight =
        findPhrases(wrappedLayout, wrappedWords, L"energy output");
    check(withRight.size() == 1 && withRight[0].pieces.size() == 1 &&
          withRight[0].pieces[0].line == 4,
          "right-column phrase still matches only its own column line");
}

static void testReadingBoundaries() {
    std::cout << "-- feature 25: gutter persistence, headings, cells, controls, panels, paragraphs --\n";
    // A wide gap on only one line is not a persistent gutter.
    {
        std::vector<ReadingWord> words = {
            rword(L"kinetic", 20, 40, 60), rword(L"energy", 260, 40, 55),
            rword(L"regular", 20, 70, 55), rword(L"text", 80, 70, 35),
        };
        const ReadingLayout layout = buildReadingLayout(words);
        check(layout.gutters.empty() && layout.columnCount == 1,
              "a gap on only one line is not accepted as a gutter");
        check(layout.lines.size() == 2 && layout.lines[0].text == L"kinetic energy",
              "the wide-gap row stays a single line when no gutter persists");
    }
    // Table cells are hard phrase boundaries.
    {
        std::vector<ReadingWord> words = {
            rword(L"kinetic", 20, 40, 60), rword(L"energy", 260, 40, 55),
        };
        words[0].cell = 1; words[1].cell = 2;
        const ReadingLayout layout = buildReadingLayout(words);
        check(layout.lines.size() == 2 && layout.links.size() == 1 &&
              layout.links[0].kind == LineJoinKind::Hard,
              "different table cells are a hard phrase boundary");
        check(findPhrases(layout, words, L"kinetic energy").empty(),
              "phrase across table cells is rejected");
    }
    // Unrelated controls are hard phrase boundaries.
    {
        std::vector<ReadingWord> words = {
            rword(L"kinetic", 20, 40, 60), rword(L"energy", 110, 40, 55),
        };
        words[0].control = 10; words[1].control = 11;
        const ReadingLayout layout = buildReadingLayout(words);
        check(layout.lines.size() == 2 && layout.links[0].kind == LineJoinKind::Hard &&
              findPhrases(layout, words, L"kinetic energy").empty(),
              "unrelated controls are a hard phrase boundary");
    }
    // Separate panels are hard boundaries even on the same baseline.
    {
        std::vector<ReadingWord> words = {
            rword(L"kinetic", 20, 40, 60), rword(L"energy", 110, 40, 55),
        };
        words[0].panel = 1; words[1].panel = 2;
        const ReadingLayout layout = buildReadingLayout(words);
        check(layout.lines.size() == 2 && layout.links[0].kind == LineJoinKind::Hard &&
              findPhrases(layout, words, L"kinetic energy").empty(),
              "separate panels are a hard phrase boundary");
    }
    // A full-width heading is separate and never soft-wraps into body text.
    {
        std::vector<ReadingWord> words = {
            rword(L"kinetic", 20, 10, 380, 24), rword(L"energy", 20, 50, 55),
        };
        words[0].heading = true;
        const ReadingLayout layout = buildReadingLayout(words);
        check(layout.headings.size() == 1 && layout.lines[0].heading &&
              layout.lines[0].fullWidth && layout.links.size() == 1 &&
              layout.links[0].kind == LineJoinKind::Hard,
              "full-width heading is tracked separately and hard-bounded from body text");
        check(findPhrases(layout, words, L"kinetic energy").empty(),
              "phrase from heading into body is rejected");
    }
    // Paragraph break: a large vertical gap is hard.
    {
        std::vector<ReadingWord> words = {
            rword(L"kinetic", 20, 40, 60), rword(L"energy", 20, 85, 55),
        };
        const ReadingLayout layout = buildReadingLayout(words);
        check(layout.lines.size() == 2 && layout.links[0].kind == LineJoinKind::Hard &&
              findPhrases(layout, words, L"kinetic energy").empty(),
              "large vertical gap (new paragraph) is a hard boundary");
    }
    // Explicit paragraph identity: same id wraps softly, different id is hard.
    {
        std::vector<ReadingWord> same = {
            rword(L"kinetic", 20, 40, 60), rword(L"energy", 20, 62, 55),
        };
        std::vector<ReadingWord> different = same;
        same[0].paragraph = 1; same[1].paragraph = 1;
        different[0].paragraph = 1; different[1].paragraph = 2;
        const ReadingLayout sameLayout = buildReadingLayout(same);
        const ReadingLayout diffLayout = buildReadingLayout(different);
        check(sameLayout.lines.size() == 2 &&
              sameLayout.links[0].kind == LineJoinKind::SoftWrap &&
              findPhrases(sameLayout, same, L"kinetic energy").size() == 1,
              "tight lines in the same paragraph form an accepted soft wrap");
        check(diffLayout.links[0].kind == LineJoinKind::Hard &&
              findPhrases(diffLayout, different, L"kinetic energy").empty(),
              "explicit paragraph identity mismatch is a hard boundary");
    }
}

static void testReadingHyphenation() {
    std::cout << "-- feature 25: end-of-line hyphen literal and joined spellings --\n";
    std::vector<ReadingWord> words = {
        rword(L"inter-", 20, 40, 55),
        rword(L"national", 20, 62, 70),
        rword(L"standards", 96, 62, 70),
    };
    const ReadingLayout layout = buildReadingLayout(words);
    check(layout.lines.size() == 2 && layout.lines[0].text == L"inter-" &&
          layout.lines[1].text == L"national standards",
          "hyphenated line break yields two lines");
    check(layout.links.size() == 1 && layout.links[0].kind == LineJoinKind::Hyphenated,
          "a line ending with a hyphen produces a hyphenated link");

    const std::vector<PhraseHit> literal =
        findPhrases(layout, words, L"inter-national", false);
    check(literal.size() == 1 && literal[0].literal == L"inter-national" &&
          literal[0].joined == L"international" && !literal[0].joinedHyphen,
          "literal spelling keeps the hyphen and reports the joined spelling too");
    if (literal.size() == 1) {
        check(literal[0].pieces.size() == 2 && literal[0].pieces[0].text == L"inter-" &&
              literal[0].pieces[1].text == L"national",
              "literal pieces keep the original spellings across two lines");
        check(literal[0].pieces[0].words.size() == 1 && literal[0].pieces[0].words[0] == 0 &&
              literal[0].pieces[1].words.size() == 1 && literal[0].pieces[1].words[0] == 1 &&
              literal[0].pieces[0].rect == words[0].bounds &&
              literal[0].pieces[1].rect == words[1].bounds,
              "literal hit keeps one rectangle per line and maps back to source words");
    }
    const std::vector<PhraseHit> disabled = findPhrases(layout, words, L"international", false);
    check(disabled.empty(), "joined spelling is not tried when joinHyphens is false");
    const std::vector<PhraseHit> joined = findPhrases(layout, words, L"international", true);
    check(joined.size() == 1 && joined[0].joinedHyphen && joined[0].joined == L"international" &&
          joined[0].literal == L"inter-national",
          "joined spelling matches when enabled and reports the literal spelling");
    if (joined.size() == 1) {
        check(joined[0].pieces.size() == 2 && joined[0].pieces[0].text == L"inter" &&
              joined[0].pieces[0].hyphenDropped && joined[0].pieces[1].text == L"national" &&
              !joined[0].pieces[1].hyphenDropped,
              "joined pieces drop the trailing hyphen while keeping per-line rectangles");
        check(joined[0].pieces[0].words.size() == 1 && joined[0].pieces[0].words[0] == 0 &&
              joined[0].pieces[1].words.size() == 1 && joined[0].pieces[1].words[0] == 1 &&
              joined[0].pieces[0].rect == words[0].bounds &&
              joined[0].pieces[1].rect == words[1].bounds,
              "joined spelling preserves the original source word mapping and boxes");
    }
    const std::vector<PhraseHit> secondLine =
        findPhrases(layout, words, L"national standards", true);
    check(secondLine.size() == 1 && secondLine[0].pieces.size() == 1 &&
          secondLine[0].pieces[0].line == 1 && secondLine[0].literal == L"national standards",
          "phrase inside the second line is found once (literal and joined deduplicated)");
    const std::vector<PhraseHit> spaced = findPhrases(layout, words, L"inter- national", true);
    check(spaced.empty(), "a space is not inserted across a hyphenated line break");
}

// ---------------------------------------------------------------------------------------------
// Feature 26 - resource scheduling (scheduler.hpp)
// ---------------------------------------------------------------------------------------------

static void testSchedulerPrimitives() {
    std::cout << "-- feature 26: pending frame slot, scan gate, memory budgets and eviction order --\n";
    // Replaceable pending passive frame slot.
    PendingFrameSlot slot;
    check(!slot.occupied() && slot.replaced() == 0 && slot.take() == 0,
          "pending frame slot starts empty");
    check(slot.offer(5) == 0 && slot.occupied() && slot.frame() == 5,
          "first passive frame occupies the pending slot");
    check(slot.offer(6) == 5 && slot.offer(7) == 6 && slot.replaced() == 2 && slot.frame() == 7 &&
          slot.occupied(),
          "newer passive frames replace the pending frame and count replacements");
    check(slot.take() == 7 && !slot.occupied(),
          "taking consumes and clears the pending slot");

    // Automatic scan gate.
    AutoScanGate gate;
    check(gate.ready() && gate.requestStep() && gate.steps() == 1,
          "first automatic scan step is allowed");
    check(!gate.requestStep() && gate.blockedAttempts() == 1 && !gate.ready(),
          "next step blocks until alignment is accepted and index committed");
    gate.acceptAlignment();
    check(!gate.ready() && !gate.requestStep() && gate.blockedAttempts() == 2,
          "accepted alignment alone does not allow the next step");
    gate.commitIndex();
    check(gate.ready() && gate.requestStep() && gate.steps() == 2 &&
          !gate.ready() && !gate.requestStep(),
          "step is allowed once alignment + index commit arrive, then resets again");
    gate.acceptAlignment();
    gate.reset();
    gate.commitIndex();
    check(!gate.ready() && !gate.requestStep(),
          "reset discards stale gate state until both signals arrive again");

    // Memory sizes and the three resident full-resolution buffers.
    const MemoryConfig memory;
    check(fullFrameBytes(memory) == 8294400LL && 3 * fullFrameBytes(memory) == 24883200LL,
          "1080p frame is 8,294,400 bytes; three resident buffers are 24,883,200 bytes (~23.73 MiB)");
    check(ocrScratchBytesPerWorker(memory) == 4147200LL,
          "OCR intermediates and scaled image add 4,147,200 bytes per active worker");
    FramePool pool(memory.residentFrames, fullFrameBytes(memory));
    pool.load(1); pool.load(2); pool.load(3); pool.load(1);  // touch 1 so 2 is LRU
    check(pool.size() == 3 && pool.bytes() == 3 * 8294400LL && pool.contains(1) &&
          pool.contains(2) && pool.contains(3),
          "three full-resolution buffers are resident within budget");
    check(pool.load(4) && pool.size() == 3 && !pool.contains(2) && pool.contains(1) &&
          pool.contains(3) && pool.contains(4) && pool.evictions() == 1 &&
          pool.bytes() == 3 * 8294400LL,
          "a fourth frame evicts the least-recently-used unpinned frame (full images evicted first)");
    FramePool pinned(3, 8294400LL);
    pinned.load(1); pinned.pin(1);
    pinned.load(2); pinned.pin(2);
    pinned.load(3); pinned.pin(3);
    check(!pinned.load(4) && pinned.size() == 3 && pinned.pinBlocked() == 1,
          "pinned frames are never evicted");
    pinned.unpin(1);
    check(pinned.load(4) && !pinned.contains(1) && pinned.contains(2) && pinned.contains(3) &&
          pinned.contains(4) && pinned.peakBytes() == 3 * 8294400LL,
          "after unpinning, only the unpinned frame may be evicted; peak stays at three buffers");

    // Separate compact text/anchor budget: anchors evicted before any compact text record,
    // and anchor eviction downgrades navigation for that result.
    CompactIndex compact(13500);
    for (int i = 1; i <= 3; ++i)
        compact.store({static_cast<Id>(i), 3000, 1000, true, NavigationQuality::Reliable});
    check(compact.recordCount() == 3 && compact.bytes() == 12000 && compact.hasAnchor(1) &&
          compact.navigationFor(1) == std::optional<NavigationQuality>(NavigationQuality::Reliable),
          "compact records within budget keep their anchors and reliable navigation");
    compact.store({4, 3000, 1000, true, NavigationQuality::Reliable});
    check(compact.bytes() == 13000 && compact.evictedAnchors() == 3 &&
          compact.evictedRecords() == 0 && compact.recordCount() == 4 &&
          !compact.hasAnchor(1) && !compact.hasAnchor(3) && compact.hasAnchor(4),
          "over budget the oldest anchors are evicted first; compact text records are kept");
    check(compact.navigationFor(1) == std::optional<NavigationQuality>(NavigationQuality::Downgraded) &&
          compact.navigationFor(3) == std::optional<NavigationQuality>(NavigationQuality::Downgraded) &&
          compact.navigationFor(4) == std::optional<NavigationQuality>(NavigationQuality::Reliable) &&
          compact.downgradedResults() == 3,
          "results whose anchor was evicted have navigation downgraded; newer anchors stay reliable");
    compact.store({5, 3000, 1000, true, NavigationQuality::Reliable});
    check(compact.bytes() == 12000 && compact.peakBytes() <= 13500 &&
          compact.evictedAnchors() == 5 && compact.evictedRecords() == 1 &&
          !compact.hasRecord(1) && compact.hasRecord(5) && !compact.hasAnchor(5) &&
          compact.navigationFor(5) == std::optional<NavigationQuality>(NavigationQuality::Downgraded) &&
          compact.recordCount() == 4,
          "after every anchor is gone the oldest compact text record is evicted; peak stays bounded");
}

static void testSchedulerPriorities() {
    std::cout << "-- feature 26: priority order, preemption, provider lane, passive slot, cancel --\n";
    const MemoryConfig memory;
    check(workPriorityRank(WorkPriority::Reveal) <
              workPriorityRank(WorkPriority::FreshVisibleSearch) &&
          workPriorityRank(WorkPriority::FreshVisibleSearch) <
              workPriorityRank(WorkPriority::CurrentScan) &&
          workPriorityRank(WorkPriority::CurrentScan) <
              workPriorityRank(WorkPriority::Speculative),
          "priority classes order reveal > fresh visible search > current scan > speculative");

    // Queued jobs dispatch in priority order on one worker.
    {
        ResourceScheduler scheduler(1, 4, memory);
        WorkRequest blocker; blocker.frame = 10; blocker.priority = WorkPriority::Reveal; blocker.serviceMs = 4;
        scheduler.submit(blocker);
        check(scheduler.activeOcrCount() == 1 && scheduler.pendingOcrCount() == 0,
              "the first submitted job starts immediately on an idle worker");
        WorkRequest spec; spec.frame = 11; spec.priority = WorkPriority::Speculative; spec.serviceMs = 10;
        WorkRequest scan; scan.frame = 12; scan.priority = WorkPriority::CurrentScan; scan.serviceMs = 10;
        WorkRequest fresh; fresh.frame = 13; fresh.priority = WorkPriority::FreshVisibleSearch; fresh.serviceMs = 10;
        WorkRequest reveal; reveal.frame = 14; reveal.priority = WorkPriority::Reveal; reveal.serviceMs = 10;
        scheduler.submit(spec);
        scheduler.submit(scan);
        scheduler.submit(fresh);
        scheduler.submit(reveal);
        check(scheduler.pendingOcrCount() == 4 && scheduler.outstandingOcr() == 5,
              "four jobs wait in the queue while the single worker is busy");
        scheduler.advance(60);
        const std::vector<CompletedWork>& done = scheduler.history();
        check(done.size() == 5 && done[0].request.frame == 10 && done[1].request.frame == 14 &&
              done[2].request.frame == 13 && done[3].request.frame == 12 &&
              done[4].request.frame == 11,
              "queued OCR jobs run reveal, fresh visible search, current scan, speculative");
    }

    // Higher-priority work preempts lower-priority active work at the quantum boundary.
    {
        ResourceScheduler scheduler(1, 4, memory);
        WorkRequest scan; scan.frame = 21; scan.priority = WorkPriority::CurrentScan; scan.serviceMs = 40;
        scheduler.submit(scan);
        scheduler.advance(5);
        WorkRequest reveal; reveal.frame = 22; reveal.priority = WorkPriority::Reveal; reveal.serviceMs = 8;
        scheduler.submit(reveal);
        scheduler.advance(15);  // boundary at t=8 preempts; reveal finishes at t=16
        bool revealFirst = false;
        bool scanFinishedBeforeReveal = false;
        for (const CompletedWork& item : scheduler.history()) {
            if (item.request.frame == 22) { revealFirst = true; break; }
            if (item.request.frame == 21) { scanFinishedBeforeReveal = true; break; }
        }
        check(scheduler.preemptions() == 1 && revealFirst && !scanFinishedBeforeReveal,
              "reveal preempts the active scan job once and completes first");
        scheduler.advance(60);
        bool scanDone = false;
        for (const CompletedWork& item : scheduler.history())
            if (item.request.frame == 21 && !item.cancelled) scanDone = true;
        check(scanDone && scheduler.history().size() == 2,
              "preempted scan job resumes with its remaining service and completes once");
    }

    // Provider work is independent from OCR.
    {
        ResourceScheduler scheduler(1, 4, memory);
        WorkRequest longOcr; longOcr.frame = 31; longOcr.priority = WorkPriority::CurrentScan; longOcr.serviceMs = 200;
        scheduler.submit(longOcr);
        scheduler.advance(3);
        WorkRequest provider; provider.kind = WorkKind::Provider; provider.priority = WorkPriority::Reveal; provider.serviceMs = 5;
        scheduler.submit(provider);
        scheduler.advance(5);
        const std::vector<CompletedWork> events = scheduler.takeCompleted();
        check(events.size() == 1 && events[0].request.kind == WorkKind::Provider &&
              events[0].completedAtMs == 8 && scheduler.maxProviderLatencyMs() == 5 &&
              scheduler.providerCompleted() == 1,
              "provider work completes in 5 ms while the OCR worker is busy with a 200 ms job");
        check(scheduler.activeOcrCount() == 1 && scheduler.outstandingOcr() == 1,
              "provider work consumes no OCR worker and does not disturb the running OCR job");
        scheduler.advance(300);
        check(scheduler.outstandingOcr() == 0, "the long OCR job still completes on its own worker");
    }

    // Passive updates use a single replaceable pending frame.
    {
        ResourceScheduler scheduler(1, 4, memory);
        WorkRequest busy; busy.frame = 41; busy.priority = WorkPriority::Reveal; busy.serviceMs = 20;
        scheduler.submit(busy);
        for (Id frame = 100; frame <= 105; ++frame) {
            WorkRequest passive;
            passive.frame = frame;
            passive.priority = WorkPriority::Speculative;
            passive.passive = true;
            passive.serviceMs = 5;
            scheduler.submit(passive);
        }
        check(scheduler.pendingOcrCount() == 1 && scheduler.outstandingOcr() == 2 &&
              scheduler.droppedPassiveFrames() == 5 && scheduler.containedPassivePending(),
              "burst of passive frames keeps one pending frame and drops the five replaced ones");
        scheduler.advance(35);
        bool sawNewest = false;
        bool sawReplaced = false;
        for (const CompletedWork& item : scheduler.history()) {
            if (item.cancelled) continue;
            if (item.request.frame == 105) sawNewest = true;
            if (item.request.passive && item.request.frame != 105) sawReplaced = true;
        }
        check(sawNewest && !sawReplaced, "only the newest pending passive frame runs after the worker frees");
    }

    // Cancel cancels scan work within one quantum while fresh visible search survives.
    {
        ResourceScheduler scheduler(1, 4, memory);
        WorkRequest scan; scan.frame = 51; scan.priority = WorkPriority::CurrentScan; scan.serviceMs = 100;
        scheduler.submit(scan);
        scheduler.advance(3);
        WorkRequest pendingScan; pendingScan.frame = 52; pendingScan.priority = WorkPriority::CurrentScan; pendingScan.serviceMs = 100;
        scheduler.submit(pendingScan);
        WorkRequest fresh; fresh.frame = 53; fresh.priority = WorkPriority::FreshVisibleSearch; fresh.serviceMs = 8;
        scheduler.submit(fresh);
        const std::size_t affected = scheduler.cancelScan();
        check(affected == 2 && scheduler.scanWorkRemaining() == 1,
              "cancelScan drops the pending scan job and marks the active scan job for stopping");
        int waited = 0;
        while (scheduler.scanWorkRemaining() > 0 && waited < 50) { scheduler.advance(1); ++waited; }
        check(waited > 0 && waited <= 4 && scheduler.scanWorkRemaining() == 0,
              "cancel latency is at most one quantum (4 ms) with no scan work left");
        scheduler.advance(20);
        bool freshDone = false;
        for (const CompletedWork& item : scheduler.history())
            if (item.request.frame == 53 && !item.cancelled) freshDone = true;
        check(freshDone && scheduler.cancelledJobs() >= 2,
              "fresh visible search keeps running after scan cancellation; cancelled jobs are counted");
    }

    // Same-frame coalescing promotes the in-flight job instead of duplicating OCR.
    {
        ResourceScheduler scheduler(1, 4, memory);
        WorkRequest scan; scan.frame = 61; scan.priority = WorkPriority::CurrentScan; scan.serviceMs = 40;
        scheduler.submit(scan);
        scheduler.advance(2);
        WorkRequest fresh; fresh.frame = 61; fresh.priority = WorkPriority::FreshVisibleSearch; fresh.serviceMs = 40;
        const Id merged = scheduler.submit(fresh);
        (void)merged;
        check(scheduler.outstandingOcr() == 1 && scheduler.promotions() == 1 &&
              scheduler.mergedSubmissions() == 1,
              "fresh visible search promotes the in-flight scan job for the same frame");
        scheduler.advance(50);
        check(scheduler.history().size() == 1 && !scheduler.history()[0].cancelled,
              "the merged job completes once");
    }
}

static void printScenarioMetrics(const char* label, const ScenarioMetrics& m) {
    std::cout << "  " << label
              << ": viewsCompleted=" << m.viewsCompleted
              << " cancelled=" << (m.cancelled ? 1 : 0)
              << " scanDurationMs=" << m.scanDurationMs
              << " peakPendingOcr=" << m.peakPendingOcrJobs
              << " peakOutstandingOcr=" << m.peakOutstandingOcrJobs
              << " peakResidentFrames=" << m.peakResidentFrames
              << " peakWorkingSet=" << m.peakWorkingSetBytes
              << " peakFrames=" << m.peakFrameBytes
              << " peakScratch=" << m.peakScratchBytes
              << " peakCompact=" << m.peakCompactBytes
              << " frameEvictions=" << m.frameEvictions
              << " anchorEvictions=" << m.compactAnchorEvictions
              << " recordEvictions=" << m.compactRecordEvictions
              << " downgraded=" << m.downgradedResults
              << " timeToCancelMs=" << m.timeToCancelMs
              << " maxInputLatencyMs=" << m.maxInputLatencyMs
              << " avgInputLatencyMs=" << m.averageInputLatencyMs
              << " keysPublished=" << m.keystrokesPublished << "/" << m.keystrokes
              << " droppedPassive=" << m.droppedPassiveFrames
              << " preemptions=" << m.preemptions
              << " promotions=" << m.promotions
              << " merged=" << m.mergedSubmissions
              << " providerLatencyMs=" << m.maxProviderLatencyMs
              << '\n';
}

static ScenarioConfig scenarioConfig(int workers) {
    ScenarioConfig config;
    config.views = 100;
    config.ocrWorkers = workers;
    config.ocrMsPerView = 40;
    config.captureMs = 2;
    config.indexCommitMs = 2;
    config.searchMs = 1;
    config.keystrokes = 12;
    config.typingStartMs = 200;
    config.typingIntervalMs = 25;
    config.cancelAtMs = 610;
    config.passiveEveryMs = 10;
    config.passiveServiceMs = 8;
    config.providerMs = 3;
    config.quantumMs = 4;
    config.memory.compactBudgetBytes = 44 * 1024;
    return config;
}

static void testSchedulerScenario() {
    std::cout << "-- feature 26: 100-view scan, slow OCR + typing burst, one worker vs parallel path --\n";
    ScenarioConfig base = scenarioConfig(1);
    const ScenarioMetrics serial = runSchedulingScenario(base);
    base.ocrWorkers = 2;
    const ScenarioMetrics parallel = runSchedulingScenario(base);
    printScenarioMetrics("1 worker", serial);
    printScenarioMetrics("parallel", parallel);

    check(serial.views == 100 && parallel.views == 100 && serial.keystrokes == 12 &&
          parallel.keystrokes == 12 && serial.cancelled && parallel.cancelled &&
          serial.keystrokesPublished == 12 && parallel.keystrokesPublished == 12,
          "same 100-view scan with a 12-keystroke burst completes typing and is cancelled on both paths");
    check(serial.viewsCompleted < 100 && parallel.viewsCompleted < 100 &&
          serial.viewsCompleted > 0 && parallel.viewsCompleted > 0,
          "cancel stops the scan before 100 views on both paths");
    check(parallel.viewsCompleted > serial.viewsCompleted,
          "parallel OCR workers complete more views before the cancel point");
    check(serial.timeToCancelMs <= 4 && parallel.timeToCancelMs <= 4 &&
          serial.timeToCancelMs >= 0 && parallel.timeToCancelMs >= 0,
          "time to cancel is within one quantum (<= 4 ms) on both paths");
    check(serial.maxInputLatencyMs > 0 && parallel.maxInputLatencyMs > 0 &&
          parallel.maxInputLatencyMs < serial.maxInputLatencyMs,
          "max input latency during the typing burst is lower on the parallel path");
    check(serial.averageInputLatencyMs <= serial.maxInputLatencyMs &&
          parallel.averageInputLatencyMs <= parallel.maxInputLatencyMs,
          "average input latency never exceeds peak latency");
    check(serial.maxInputLatencyMs <= 40 && parallel.maxInputLatencyMs <= 40,
          "typing latency stays bounded by one view's slow OCR time");
    check(serial.peakPendingOcrJobs <= 3 && parallel.peakPendingOcrJobs <= 3 &&
          serial.peakOutstandingOcrJobs <= 4 && parallel.peakOutstandingOcrJobs <= 4,
          "queue length stays bounded by priority classes and the single replaceable passive frame");
    check(serial.peakResidentFrames <= 3 && parallel.peakResidentFrames <= 3 &&
          serial.peakFrameBytes <= 3 * 8294400LL && parallel.peakFrameBytes <= 3 * 8294400LL &&
          serial.peakResidentFrames == 3 && parallel.peakResidentFrames == 3,
          "no more than three resident full-resolution buffers (24.9 MB frames) are held at once");
    check(serial.peakScratchBytes == 4147200LL && parallel.peakScratchBytes == 2 * 4147200LL,
          "peak OCR intermediates/scaled images are counted per active worker (1 vs 2 workers)");
    check(parallel.peakWorkingSetBytes > serial.peakWorkingSetBytes &&
          serial.peakWorkingSetBytes >= serial.peakFrameBytes + serial.peakScratchBytes,
          "parallel path has a higher peak working set because two OCR scratch sets are live");
    check(serial.peakCompactBytes <= 44 * 1024 && parallel.peakCompactBytes <= 44 * 1024 &&
          serial.compactAnchorEvictions > 0 && serial.compactRecordEvictions > 0 &&
          serial.downgradedResults == serial.compactAnchorEvictions &&
          parallel.compactAnchorEvictions > 0 && parallel.compactRecordEvictions > 0 &&
          parallel.downgradedResults == parallel.compactAnchorEvictions,
          "separate compact budget stays bounded: anchors evicted first and navigation downgraded");
    check(serial.frameEvictions > 0 && parallel.frameEvictions > 0,
          "full-resolution frames are evicted as the scan moves past the three resident buffers");
    check(serial.droppedPassiveFrames > 0 && parallel.droppedPassiveFrames > 0,
          "passive update bursts drop intermediate frames through the single pending slot");
    check(serial.providerJobsCompleted == 1 && parallel.providerJobsCompleted == 1 &&
          serial.maxProviderLatencyMs == 3 && parallel.maxProviderLatencyMs == 3,
          "provider work completes in its own 3 ms lane independent of slow OCR on both paths");
    check(serial.promotions > 0 && serial.mergedSubmissions > 0 && parallel.promotions > 0 &&
          parallel.mergedSubmissions > 0,
          "fresh visible search promotes the visible frame's OCR instead of duplicating work");
    check(serial.gateBlockedAttempts == 0 && parallel.gateBlockedAttempts == 0,
          "automatic scan respects the alignment + index-commit gate (no outrun attempts)");

    // Full 100-view scan without cancel: the parallel path finishes sooner with a larger peak
    // working set; both paths complete every view and respect the memory limits.
    ScenarioConfig fullConfig = scenarioConfig(1);
    fullConfig.cancelAtMs = -1;
    fullConfig.keystrokes = 0;
    const ScenarioMetrics serialFull = runSchedulingScenario(fullConfig);
    fullConfig.ocrWorkers = 2;
    const ScenarioMetrics parallelFull = runSchedulingScenario(fullConfig);
    printScenarioMetrics("1 worker full", serialFull);
    printScenarioMetrics("parallel full", parallelFull);
    check(serialFull.viewsCompleted == 100 && parallelFull.viewsCompleted == 100 &&
          !serialFull.cancelled && !parallelFull.cancelled,
          "all 100 views complete when the scan is not cancelled");
    check(parallelFull.scanDurationMs < serialFull.scanDurationMs &&
          parallelFull.scanDurationMs * 3 < serialFull.scanDurationMs * 2,
          "parallel path finishes the 100-view scan substantially sooner than one OCR worker");
    check(parallelFull.peakWorkingSetBytes > serialFull.peakWorkingSetBytes &&
          serialFull.peakWorkingSetBytes > 3 * 8294400LL &&
          parallelFull.peakWorkingSetBytes > 3 * 8294400LL,
          "full scan working set includes OCR intermediates and scaled images above the frame buffers");
    check(serialFull.peakResidentFrames <= 3 && parallelFull.peakResidentFrames <= 3 &&
          serialFull.peakCompactBytes <= 44 * 1024 && parallelFull.peakCompactBytes <= 44 * 1024,
          "full scan never exceeds three resident frames or the separate compact budget");
    check(serialFull.downgradedResults == 100 && parallelFull.downgradedResults == 100 &&
          serialFull.compactRecordEvictions > 0 && parallelFull.compactRecordEvictions > 0,
          "all 100 results had their anchors evicted under the compact budget; navigation downgraded");
}

int main() {
    std::cout << std::unitbuf;
    testSelectionSyncInsertTenAndDelete();
    testSelectionSyncRereadTiesAndEdits();
    testFuzzyDistance();
    testFuzzyFixtureRankingAndAccuracy();
    testReadingLineGrouping();
    testReadingOrderColumnsAndWrap();
    testReadingBoundaries();
    testReadingHyphenation();
    testSchedulerPrimitives();
    testSchedulerPriorities();
    testSchedulerScenario();
    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) {
        std::cout << failures << " FAILED\n";
        return 1;
    }
    std::cout << "ALL PASS\n";
    return 0;
}
