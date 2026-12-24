#include "../src/document.hpp"
#include "../src/merge.hpp"
#include "../src/reveal.hpp"
#include "../src/selection.hpp"
#include "../src/session.hpp"
#include "../src/targeting.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace vf;

static int failures = 0;
static int total = 0;

static bool pointApprox(Point a, Point b, double eps = 1e-9) {
    return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps;
}

static void check(bool condition, const std::string& name) {
    ++total;
    if (condition) {
        std::cout << "PASS " << name << '\n';
    } else {
        ++failures;
        std::cout << "FAIL " << name << '\n';
    }
}

static void testNormalizationSourceIntervals() {
    std::cout << "-- normalization source intervals --\n";
    const Block ligature = makeBlock(1, 1, 1, L"\uFB01le");  // ﬁle -> file
    check(ligature.normalized == L"file" &&
          ligature.originalOffsets.size() == ligature.normalized.size() + 1 &&
          ligature.sourceSpans.size() == ligature.normalized.size(),
          "ligature block carries boundary offsets and one source span per normalized char");
    const auto whole = sourceSpanFor(ligature, 0, 4);
    check(whole && whole->begin == 0 && whole->end == 3 &&
          sourceText(ligature, 0, 4) == L"\uFB01le" &&
          blockSpanText(ligature, 0, 4) == std::optional<std::wstring>(L"\uFB01le"),
          "whole expanded occurrence maps to the complete original spelling");
    const auto middle = sourceSpanFor(ligature, 1, 2);
    check(middle && middle->begin == 0 && middle->end == 1 &&
          sourceText(ligature, 1, 2) == L"\uFB01" &&
          blockSpanText(ligature, 1, 2) == std::optional<std::wstring>(L"\uFB01"),
          "a hit starting/ending inside an NFKC expansion maps to the full ligature source span");

    const Block composed = makeBlock(2, 1, 1, L"cafe\u0301");  // café
    check(composed.normalized == L"caf\u00E9" &&
          sourceText(composed, 3, 4) == L"e\u0301",
          "a base + combining mark maps back to both source characters");
    check(sourceText(composed, 2, 4) == L"fe\u0301",
          "a span touching a composed character keeps preceding source characters");

    const Block spaces = makeBlock(3, 1, 1, L"a \t b");
    check(spaces.normalized == L"a b" && sourceText(spaces, 1, 2) == L" \t ",
          "collapsed whitespace maps to the complete source whitespace run");

}

static void testReadingFlowAndDisconnectedSegments() {
    std::cout << "-- reading flow and disconnected visual segments --\n";
    std::vector<Block> blocks = {
        makeBlock(1, 1, 1, L"energy"),
        makeBlock(2, 1, 1, L"transfer"),
        makeBlock(3, 1, 1, L"distant"),
        makeBlock(4, 2, 1, L"energy"),
        makeBlock(5, 2, 1, L"transfer"),
    };
    DocumentIndex document(blocks);
    check(document.find(L"energy transfer").empty(),
          "distant sampled pages never concatenate boundary words into a phrase");
    check(document.find(L"transfer distant").empty(),
          "hard boundaries without a join remain separate");

    document.addReadingJoin(ReadingJoin{1, 2, ReadingJoinKind::SoftWrap});
    const auto joined = document.find(L"energy transfer");
    check(joined.size() == 1 && joined[0].block == 1 && joined[0].begin == 0 &&
          joined[0].end == 15,
          "soft wrapped / contiguous blocks join across their boundary once");
    const auto pieces = joined.empty() ? std::vector<DocumentIndex::HitPiece>{}
                                       : document.pieces(joined[0], L"energy transfer");
    check(pieces.size() == 2 && pieces[0].hit.block == 1 && pieces[0].begin == 0 &&
          pieces[0].end == 6 && pieces[1].hit.block == 2 && pieces[1].begin == 0 &&
          pieces[1].end == 8,
          "a crossing hit expands into one local span per contributing block");
    const auto transferHits = document.find(L"transfer");
    check(transferHits.size() == 2 && transferHits[0].block == 2 &&
          transferHits[0].begin == 0 && transferHits[0].end == 8 &&
          transferHits[1].block == 5,
          "the trailing block still reports its own in-block occurrence without duplicating");

    document.addReadingJoin(ReadingJoin{2, 3, ReadingJoinKind::Hard});
    check(document.find(L"transfer distant").empty(),
          "a hard reading boundary does not join a phrase");
    document.addReadingJoin(ReadingJoin{3, 4, ReadingJoinKind::Contiguous});
    check(document.find(L"distant energy").empty(),
          "a join across different panes is rejected");

    // Explicit contiguous edges establish adjacency only when supplied; a visual scroll jump
    // leaves two islands with no cross-island phrase.
    DocumentIndex islands({makeBlock(10, 3, 1, L"energy"), makeBlock(11, 3, 1, L"transfer")});
    check(islands.find(L"energy transfer").empty(),
          "two observed islands stay disconnected until adjacency is established");
    islands.addReadingJoin(ReadingJoin{10, 11, ReadingJoinKind::Contiguous});
    check(islands.find(L"energy transfer").size() == 1,
          "established overlap/position adjacency enables the cross-boundary phrase");

    const DocumentSegment segment{1, 1, {1, 2}, 0, 15, true};
    check(segment.blocks.size() == 2 && segment.positionsKnown,
          "document segments group verified islands with optional known positions");

    DocumentIndex fanOut({makeBlock(20, 4, 1, L"one"), makeBlock(21, 4, 1, L"two"),
                          makeBlock(22, 4, 1, L"three")});
    fanOut.addReadingJoin(ReadingJoin{20, 21, ReadingJoinKind::Contiguous});
    fanOut.addReadingJoin(ReadingJoin{20, 22, ReadingJoinKind::Contiguous});
    check(fanOut.find(L"one two").empty() && fanOut.find(L"one three").empty(),
          "an ambiguous fan-out join stays a hard boundary");
}

static void testSelectionExcerptsAndExpandedSpans() {
    std::cout << "-- selection excerpts and expanded source spans --\n";
    const Block ligature = makeBlock(1, 1, 1, L"\uFB01le");
    const auto hit = DocumentIndex({ligature}).find(L"i");
    check(hit.size() == 1, "a hit inside an expanded ligature is found");
    SelectionKey key;
    if (!hit.empty()) key = makeSelectionKey(ligature, hit.front());
    check(!hit.empty() && key.begin == 1 && key.end == 2 &&
          key.sourceBegin == 0 && key.sourceEnd == 1,
          "selection key maps an expanded hit to its full source interval");

    const std::wstring text = L"abcdefgh" L"target" L"QQQQQQQQ" L"abcdefgh" L"target" L"QQQQQQQQ";
    const Block block = makeBlock(50, 1, 1, text);
    const std::vector<Hit> hits = DocumentIndex({block}).find(L"target");
    SelectionKey ambiguousKey = makeSelectionKey(block, hits[0]);
    ambiguousKey.begin = 1;
    ambiguousKey.end = 7;
    ambiguousKey.sourceBegin = 1;
    ambiguousKey.sourceEnd = 7;
    SelectionTracker tracker;
    tracker.select(ambiguousKey, 1);
    const Reconciliation result = tracker.reconcile({block}, hits);
    check(result.status == SelectionStatus::Ambiguous && result.excerpts.size() == 2 &&
          result.excerpts[0].find(L"[target]") != std::wstring::npos &&
          result.excerpts[1].find(L"[target]") != std::wstring::npos &&
          result.message.find(result.excerpts[0]) != std::wstring::npos &&
          result.message.find(result.excerpts[1]) != std::wstring::npos,
          "ambiguous reconciliation reports excerpts for both candidates");
}

static void testUnexploredGapNavigation() {
    std::cout << "-- unexplored gap navigation --\n";
    const std::vector<Hit> hits = {
        Hit{1, 1, 0, 6}, Hit{2, 1, 0, 8}, Hit{3, 1, 0, 6}};
    Navigator navigator;
    navigator.setHits(hits, 0, false);
    navigator.markGap(0);
    Proposal proposal = navigator.propose(+1);
    check(proposal.hit && proposal.index == 1 && proposal.unexploredGap &&
          proposal.jumpToKnown && proposal.actionLabel == L"Jump to known result",
          "a known hit beyond an unexplored gap is labelled Jump to known result");
    check(navigator.inspectGap(0) && !navigator.inspectGap(0) && navigator.gaps().empty(),
          "inspecting the gap clears the warning once");
    proposal = navigator.propose(+1);
    check(proposal.hit && proposal.index == 1 && !proposal.unexploredGap &&
          !proposal.jumpToKnown,
          "the next proposal is unlabelled after the gap is inspected");
    const auto outcome = navigator.move(+1, [&](const Hit&) {
        RevealResult result;
        result.confirmed = true;
        result.regions.push_back(Box{0, 0, 10, 10});
        return result;
    });
    check(outcome.moved && outcome.selected && outcome.selected->block == 2,
          "a normal move commits after reveal confirmation");

    Navigator gapMove;
    gapMove.setHits(hits, 0, false);
    gapMove.markGap(0);
    const auto movedAcross = gapMove.move(+1, [&](const Hit&) {
        RevealResult result;
        result.confirmed = true;
        return result;
    });
    check(movedAcross.moved && movedAcross.unexploredGap && movedAcross.jumpToKnown &&
          movedAcross.actionLabel == L"Jump to known result",
          "MoveOutcome carries the unexplored-gap label when crossing a gap");
}

static void testRelayoutRevision() {
    std::cout << "-- relayout revision and cancellation --\n";
    SessionState session;
    session.open({100, 200});
    session.editQuery(L"automatic");
    const auto before = session.revision();
    const auto nav = session.requestNavigation();
    check(session.relayout(), "relayout succeeds on an active session");
    const auto after = session.revision();
    check(after.layout == before.layout + 1 && after.session == before.session &&
          after.frame == before.frame && after.query == before.query &&
          session.query() == L"automatic" && !session.navigationCurrent(nav),
          "relayout advances only the layout revision and cancels pending motion");
    SessionState closed;
    check(!closed.relayout() && closed.revision().layout == 0,
          "relayout is ignored while closed");
}

static void testCoordinatesAfterPaneMove() {
    std::cout << "-- coordinate ownership after move/scale --\n";
    const Coordinates coords{-1920, -120, 1920, 1080, 1281, 721};
    const Point capturePoint{200, 100};
    const Point leftDesktop = captureToDesktop(coords, capturePoint);
    const Box leftPane{-1920, -120, 1920, 1080};
    const Box movedPane{-1000, 50, 1920, 1080};
    const auto contentLeft = desktopToContent(leftDesktop, leftPane);
    const auto contentMoved = desktopToContent(leftDesktop, movedPane);
    check(contentLeft.x != contentMoved.x && contentLeft.y != contentMoved.y &&
          pointApprox(contentToDesktop(contentMoved, movedPane), leftDesktop),
          "pane movement changes content coordinates while desktop coordinates stay fixed");
}

int main() {
    std::cout << std::unitbuf;
    testNormalizationSourceIntervals();
    testReadingFlowAndDisconnectedSegments();
    testSelectionExcerptsAndExpandedSpans();
    testUnexploredGapNavigation();
    testRelayoutRevision();
    testCoordinatesAfterPaneMove();
    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) return 1;
    std::cout << "ALL PASS\n";
    return 0;
}
