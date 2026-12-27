#include "../src/actions.hpp"
#include "../src/multi_window.hpp"
#include "../src/nested_panels.hpp"
#include "../src/table_scan.hpp"
#include <cmath>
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

// =============================================================================================
// Feature 31 - horizontal traversal and wide tables
// =============================================================================================
static TableCell tableCell(const std::wstring& text, TableRect frame,
                           std::optional<int> nativeRow = std::nullopt,
                           std::optional<int> nativeCol = std::nullopt) {
    TableCell cell;
    cell.text = text;
    cell.frame = frame;
    cell.nativeRow = nativeRow;
    cell.nativeCol = nativeCol;
    return cell;
}

static void testWideTableFrozenSeparatorsAndGrid() {
    std::cout << "-- feature 31: frozen columns/headers, grid inference and native coords --\n";
    const TableRect viewport{0, 0, 600, 400};
    const TableInsets insets{120, 40, 0, 0};
    const TableRect body = tableBodyViewport(viewport, insets);
    check(body == TableRect{120, 40, 480, 360}, "frozen column A and header reduce the body viewport");

    std::vector<TableCell> cells;
    // Frozen header row (entirely above body.top=40).
    const wchar_t* headers[] = {L"Region", L"Q1", L"Q2", L"Q3", L"Q4"};
    const int headerX[] = {10, 130, 250, 370, 490};
    for (int c = 0; c < 5; ++c)
        cells.push_back(tableCell(headers[c], {headerX[c], 10, 100, 20}));
    // Frozen column A row labels (entirely left of body.x=120).
    const wchar_t* labels[] = {L"Alpha", L"Beta", L"Gamma"};
    for (int r = 0; r < 3; ++r)
        cells.push_back(tableCell(labels[r], {10, 55 + r * 50, 100, 20}));
    // Body 3 rows x 4 columns. Adjacent N/A cells share text but are distinct cells.
    const wchar_t* bodyText[3][4] = {
        {L"N/A", L"N/A", L"2", L"3"},
        {L"11", L"21", L"31", L"41"},
        {L"12", L"22", L"32", L"Target"},
    };
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            cells.push_back(tableCell(bodyText[r][c], {130 + c * 115, 60 + r * 50, 105, 30}));

    const TableSplit split = splitTableCells(cells, viewport, insets);
    check(split.frozen.size() == 8 && split.body.size() == 12,
          "frozen column/header cells are separated before any body cell matching");
    bool frozenOverlapsBody = false;
    for (const auto& cell : split.frozen)
        if (intersectTableRect(cell.frame, body)) frozenOverlapsBody = true;
    check(!frozenOverlapsBody && split.frozen.size() == 8,
          "frozen cells never intersect the usable body region");
    bool bodyClipped = true;
    for (const auto& cell : split.body)
        if (!tableRectContains(body, cell.frame) || cell.frozen) bodyClipped = false;
    check(bodyClipped, "body cells are clipped to the body viewport and marked non-frozen");

    // A cell straddling the frozen/body border is clipped into body rather than discarded.
    const TableSplit straddle = splitTableCells(
        {tableCell(L"straddle", {100, 60, 100, 30})}, viewport, insets);
    check(straddle.frozen.empty() && straddle.body.size() == 1 &&
          straddle.body[0].frame == TableRect{120, 60, 80, 30},
          "a cell intersecting the body border is clipped to the body, not treated as frozen");

    const TableGrid grid = buildTableGrid(split.body);
    check(grid.rows == 3 && grid.cols == 4 && grid.cells.size() == 12,
          "raster body grid infers three rows and four columns");
    check(grid.rowBaselines.size() == 3 && grid.rowBaselines[0] == 75.0 &&
          grid.rowBaselines[1] == 125.0 && grid.rowBaselines[2] == 175.0,
          "shared row baselines are inferred from row centre bands");
    check(grid.columnSeparators.size() == 3 && grid.columnSeparators[0] == 240.0 &&
          grid.columnSeparators[1] == 355.0 && grid.columnSeparators[2] == 470.0,
          "column separators are inferred between adjacent raster column bands");
    bool inferredSource = true;
    for (const auto& cell : grid.cells)
        if (cell.source != TableCoordSource::RasterInferred) inferredSource = false;
    check(inferredSource, "raster cells are tagged as inferred coordinates");

    const auto nas = findTableCells(grid, L"n/a");
    check(nas.size() == 2 && nas[0]->id != nas[1]->id &&
          nas[0]->row == 0 && nas[0]->col == 0 && nas[1]->row == 0 && nas[1]->col == 1,
          "adjacent same-value cells keep separate identities from row/column coordinates");

    const auto targetCells = findTableCells(grid, L"target");
    check(targetCells.size() == 1 && targetCells[0]->row == 2 && targetCells[0]->col == 3 &&
          targetCells[0]->text == L"Target",
          "the bottom-right body target is found once at inferred row 2, column 3");

    // One occurrence of the row label, held in frozen column A and excluded from body matches.
    const auto bodyGamma = findTableCells(grid, L"Gamma");
    const TableGrid frozenGrid = buildTableGrid(split.frozen);
    const auto frozenGamma = findTableCells(frozenGrid, L"Gamma");
    const auto bodyQ1 = findTableCells(grid, L"Q1");
    const auto frozenQ1 = findTableCells(frozenGrid, L"Q1");
    check(bodyGamma.empty() && frozenGamma.size() == 1 && bodyQ1.empty() && frozenQ1.size() == 1,
          "row label Gamma occurs once in frozen column A and frozen headers stay out of body matching");

    // Native row/column coordinates are preferred over inferred geometry.
    std::vector<TableCell> nativeCells = {
        tableCell(L"native A", {130, 60, 100, 30}, 5, 7),
        tableCell(L"native B", {250, 60, 100, 30}, 5, 8),
    };
    const TableGrid nativeGrid = buildTableGrid(nativeCells);
    check(nativeGrid.rows == 6 && nativeGrid.cols == 9 &&
          nativeGrid.cells[0].row == 5 && nativeGrid.cells[0].col == 7 &&
          nativeGrid.cells[1].row == 5 && nativeGrid.cells[1].col == 8 &&
          nativeGrid.cells[0].source == TableCoordSource::Native &&
          nativeGrid.cells[0].id == tableCellKey(5, 7) &&
          nativeGrid.cells[1].id == tableCellKey(5, 8),
          "exposed native row/column coordinates are preferred and shape cell identity");

    std::vector<TableCell> mixedCells = {tableCell(L"mixed", {130, 60, 100, 30}, 4, std::nullopt)};
    const TableGrid mixedGrid = buildTableGrid(mixedCells);
    check(mixedGrid.rows == 5 && mixedGrid.cells[0].row == 4 && mixedGrid.cells[0].col == 0 &&
          mixedGrid.cells[0].source == TableCoordSource::Mixed,
          "a cell exposing only a native row keeps it and infers the missing column");
}

static void testWideTableMotionRelocationTraversalAndCorners() {
    std::cout << "-- feature 31: two-axis motion, relocation, strip reversal and covered corners --\n";

    const MovementCheck horizontal = measureMovement2D(300, 0, 300, 0);
    check(horizontal.accepted && !horizontal.diagonalDrift && !horizontal.driftX &&
          !horizontal.driftY && !horizontal.missingX && !horizontal.missingY,
          "pure horizontal movement is accepted with no drift");
    const MovementCheck driftX = measureMovement2D(0, 300, 25, 300);
    check(!driftX.accepted && driftX.diagonalDrift && driftX.driftX && !driftX.driftY &&
          !driftX.missingY,
          "vertical movement with x displacement detects diagonal drift");
    const MovementCheck driftY = measureMovement2D(300, 0, 300, -4, 1);
    check(!driftY.accepted && driftY.diagonalDrift && driftY.driftY,
          "horizontal movement with y displacement detects diagonal drift");
    const MovementCheck jitter = measureMovement2D(0, 300, 2, 300, 3);
    check(jitter.accepted && !jitter.diagonalDrift,
          "measured jitter within tolerance is not flagged as drift");
    const MovementCheck both = measureMovement2D(300, 200, 300, 200);
    check(both.accepted && !both.diagonalDrift, "two-axis request moving both axes is accepted");
    const MovementCheck reversed = measureMovement2D(300, 200, -300, 200);
    check(!reversed.accepted && reversed.diagonalDrift && reversed.driftX,
          "opposite-sign movement on a requested axis is drift");
    const MovementCheck missing = measureMovement2D(0, 300, 0, 0);
    check(!missing.accepted && missing.missingY && !missing.diagonalDrift,
          "a requested axis that does not move is rejected without inventing drift");

    // Frozen column A + header, target in the bottom-right corner of a wide/tall table.
    const TableRect viewport{0, 0, 600, 400};
    const TableInsets insets{120, 40, 0, 0};
    const TableRect body = tableBodyViewport(viewport, insets);
    const TableRect targetDoc{1000, 720, 100, 40};  // bottom-right of the 1120x760 table
    const TableOffset xy{640, 400};                 // max body offsets: (1120-480, 760-360)
    const TableRect targetStart = tableFrameForDocument(targetDoc, TableOffset{0, 0});
    const TableRect targetXOnly = tableFrameForDocument(targetDoc, TableOffset{640, 0});
    const TableRect targetYOnly = tableFrameForDocument(targetDoc, TableOffset{0, 400});
    const TableRect targetFrame = tableFrameForDocument(targetDoc, xy);
    check(targetXOnly.x == 360 && targetXOnly.y == 720 &&
          targetYOnly.x == 1000 && targetYOnly.y == 320,
          "relocation moves x and y independently with their respective offsets");
    check(targetFrame == TableRect{360, 320, 100, 40} && targetFrame.x != targetStart.x &&
          targetFrame.y != targetStart.y,
          "the bottom-right target relocates correctly on both axes at final offset");
    check(tableDocumentForFrame(targetFrame, xy) == targetDoc &&
          tableRectContains(body, targetFrame),
          "relocated target maps back to its document rectangle and stays in the body viewport");
    check(targetStart == TableRect{1000, 720, 100, 40},
          "unscrolled target retains its document coordinates");

    // Alternating strip traversal: strip 0 right, strip 1 left, strip 2 right.
    StripTraversal traversal(3, 700, 300, 250);
    std::vector<StripMove> moves;
    while (auto move = traversal.next()) moves.push_back(*move);
    check(traversal.done() && moves.size() == 11,
          "three strips with 700px travel and 300px steps emit 11 bounded moves");
    check(moves[0].strip == 0 && moves[0].dx == 300 && moves[0].dy == 0 &&
          moves[0].startsStrip && !moves[0].endsStrip && !moves[0].verticalStep &&
          moves[1].dx == 300 && moves[2].dx == 100 && moves[2].endsStrip,
          "strip 0 traverses rightward with a bounded final 100px step");
    check(moves[3].verticalStep && moves[3].strip == 0 && moves[3].dx == 0 &&
          moves[3].dy == 250 && moves[3].endsStrip,
          "a vertical step advances to the next strip without horizontal motion");
    check(moves[4].strip == 1 && moves[4].dx == -300 && moves[4].startsStrip &&
          moves[5].dx == -300 && moves[6].dx == -100 && moves[6].endsStrip &&
          moves[7].verticalStep && moves[7].strip == 1 && moves[7].dy == 250,
          "strip 1 reverses direction and traverses leftward");
    check(moves[8].strip == 2 && moves[8].dx == 300 && moves[8].startsStrip &&
          moves[9].dx == 300 && moves[10].dx == 100 && moves[10].endsStrip &&
          !moves[10].verticalStep,
          "strip 2 reverses again and the last strip ends without a vertical step");
    int horizontalMoves = 0, verticalMoves = 0;
    for (const auto& move : moves) {
        if (move.verticalStep) ++verticalMoves;
        else ++horizontalMoves;
    }
    check(horizontalMoves == 9 && verticalMoves == 2,
          "traversal emits one horizontal strip at a time between vertical advances");

    // Covered rectangles per segment and missing-corner flags.
    const TableRect content{0, 0, 1120, 760};
    TableCoverage coverage;
    coverage.beginSegment(1, content);
    coverage.beginSegment(2, content);
    const TableCornerFlags initial = coverage.missingCorners(1, 40);
    check(initial.missingCount() == 4 && initial.missing() == std::vector<int>({0, 1, 2, 3}),
          "a fresh segment flags all four missing corners");
    coverage.addCovered(1, {0, 0, 300, 120});
    check(coverage.missingCorners(1, 40).topLeft &&
          !coverage.missingCorners(1, 40).topRight &&
          coverage.missingCorners(2, 40).missingCount() == 4,
          "coverage is tracked per segment: covering top-left does not affect another segment");
    coverage.addCovered(1, {820, 0, 300, 120});
    coverage.addCovered(1, {0, 640, 300, 120});
    const TableCornerFlags three = coverage.missingCorners(1, 40);
    check(three.topLeft && three.topRight && three.bottomLeft && !three.bottomRight &&
          three.missingCount() == 1 && three.missing() == std::vector<int>({3}),
          "only the bottom-right corner remains missing after three corners are covered");
    coverage.addCovered(1, {1000, 740, 60, 10});
    check(!coverage.missingCorners(1, 40).bottomRight,
          "a partial rectangle away from the corner does not mark it covered");
    coverage.addCovered(1, {1080, 720, 40, 20});
    check(!coverage.missingCorners(1, 40).bottomRight,
          "covering half of the bottom-right corner square still flags the missing corner");
    coverage.addCovered(1, {1080, 740, 40, 20});
    check(coverage.missingCorners(1, 40).complete() &&
          coverage.missingCorners(1, 40).missing().empty(),
          "union coverage of two rectangles completes the bottom-right corner");
    check(coverage.coveredArea(1) == 110200 && coverage.coveredArea(2) == 0,
          "exact covered area is computed from the rectangle union without double counting");
    check(!coverage.missingCorners(99, 40).complete(),
          "missing corner query for an unknown segment reports incomplete coverage");
}

// =============================================================================================
// Feature 32 - nested panels
// =============================================================================================
static NestedTarget settingsTarget() {
    NestedTarget target;
    NestedPaneLevel root;
    root.pane = 100;
    root.slot = 10;
    root.document = 1000;
    root.context = L"Settings";
    root.scrollAnchor = {0, 0};
    root.viewport = {0, 0, 800, 600};
    root.clip = {0, 0, 800, 600};
    NestedPaneLevel list;
    list.pane = 201;
    list.slot = 501;
    list.document = 7;
    list.context = L"Startup";
    list.scrollAnchor = {0, 0};
    list.transform = LocalTransform{1.0, 1.0, 100.0, 700.0};
    list.viewport = {100, 700, 400, 200};
    list.clip = {0, 0, 400, 200};
    target.levels = {root, list};
    return target;
}

static PaneInstance selectedListInstance(Id pane) {
    PaneInstance instance;
    instance.pane = pane;
    instance.slot = 501;
    instance.document = 7;
    instance.name = L"Startup apps";
    instance.context = L"Startup";
    instance.scrollAnchor = {0, 0};
    instance.transform = LocalTransform{1.0, 1.0, 100.0, 400.0};
    instance.viewport = {100, 400, 400, 200};
    instance.clip = {0, 0, 400, 200};
    return instance;
}

static PaneInstance siblingListInstance(Id pane) {
    PaneInstance instance;
    instance.pane = pane;
    instance.slot = 502;
    instance.document = 7;
    instance.name = L"Startup apps";  // identical display name, distinct identity
    instance.context = L"Startup";
    instance.scrollAnchor = {0, 0};
    instance.transform = LocalTransform{1.0, 1.0, 100.0, 400.0};
    instance.viewport = {100, 400, 400, 200};
    instance.clip = {0, 0, 400, 200};
    return instance;
}

static void testNestedSettingsListsRevealAndAmbiguity() {
    std::cout << "-- feature 32: identically named lists, reacquire, reveal and ancestor clips --\n";
    const NestedTarget target = settingsTarget();
    const Box resultLocal{10, 500, 120, 20};

    // Two identically named lists; only the selected chain (root 100 -> list 201) supplies results.
    std::vector<NestedPanelResult> allResults = {
        NestedPanelResult{{100, 201}, L"Enable startup apps", Box{10, 500, 120, 20}},
        NestedPanelResult{{100, 202}, L"Enable startup apps", Box{10, 500, 120, 20}},
    };
    auto selectedResults = resultsFromSelectedChain(allResults, target);
    check(selectedResults.size() == 1 && selectedResults[0].paneChain == std::vector<Id>({100, 201}) &&
          selectedResults[0].text == L"Enable startup apps",
          "only the selected identically named list supplies results");
    check(target.containsPane(201) && target.containsPane(100) && !target.containsPane(202) &&
          target.paneIds().levels == std::vector<Id>({100, 201}),
          "the target chain names selected pane IDs and excludes the sibling list");

    // Shared row baselines/clips before any movement: child is hidden below the root clip.
    check(!ancestorClipIntersection(target).has_value() &&
          !visibleNestedBox(target, resultLocal).has_value(),
          "hidden child clip makes the ancestor clip intersection empty");
    check(scrollToReveal(target.levels[1].viewport, target.levels[0].clip) == ScrollDelta{0, 300},
          "exposing the child requires a 300px downward scroll of the parent");

    NestedRevealController controller;
    controller.start(target, resultLocal);
    const NestedAction expose = controller.next();
    check(expose.kind == NestedActionKind::MoveChildIntoView && expose.level == 0 &&
          expose.pane == 100 && expose.dx == 0 && expose.dy == 300,
          "reveal first moves the current parent pane to expose the child");
    check(controller.target().levels[0].scrollAnchor == Point{0, 300} &&
          controller.target().levels[0].scrollAnchor.x == 0,
          "parent scroll anchor records the two-axis movement");
    check(controller.target().levels[1].viewport.y == 400 &&
          controller.target().levels[1].transform.translateY == 400,
          "child viewport and local transform follow the parent scroll");

    const NestedAction askReacquire = controller.next();
    check(askReacquire.kind == NestedActionKind::ReacquireChild && askReacquire.level == 1 &&
          askReacquire.pane == 201 && askReacquire.dx == 0 && askReacquire.dy == 0,
          "after exposing the child the controller asks to reacquire its instance");

    // Parent layout change recreated the list (201 -> 211); sibling has identical name.
    std::vector<PaneInstance> candidates = {
        selectedListInstance(211),
        siblingListInstance(202),
    };
    PaneInstance wrongContext = selectedListInstance(212);
    wrongContext.context = L"General";
    wrongContext.name = L"Startup apps";
    candidates.push_back(wrongContext);
    PaneInstance wrongDocument = selectedListInstance(213);
    wrongDocument.document = 8;
    candidates.push_back(wrongDocument);

    const ReacquireResult resolved = controller.resolveChild(candidates);
    check(resolved.status == ReacquireStatus::Resolved && resolved.matches == 1 &&
          resolved.instance && resolved.instance->pane == 211,
          "recreated child is resolved by slot, document and local context, not display name");
    check(controller.target().levels[1].pane == 211 && !controller.paused() &&
          controller.stage() == NestedStage::RevealInner,
          "controller adopts the reacquired pane instance before descending");

    const std::vector<NestedPanelResult> newChainResults = {
        NestedPanelResult{{100, 211}, L"Enable startup apps", Box{10, 500, 120, 20}},
        NestedPanelResult{{100, 202}, L"Enable startup apps", Box{10, 500, 120, 20}},
    };
    auto reacquiredResults = resultsFromSelectedChain(newChainResults, controller.target());
    check(reacquiredResults.size() == 1 && reacquiredResults[0].paneChain == std::vector<Id>({100, 211}) &&
          resultsFromSelectedChain(allResults, controller.target()).empty(),
          "results from the destroyed list handle are retired after reacquisition");

    const NestedAction revealInner = controller.next();
    check(revealInner.kind == NestedActionKind::RevealInnerRow && revealInner.level == 1 &&
          revealInner.pane == 211 && revealInner.dx == 0 && revealInner.dy == 320,
          "inner row reveal moves the reacquired child pane, never the stale 201 handle");
    check(controller.target().levels[1].scrollAnchor.y == 320 &&
          controller.resultLocal().y == 180,
          "inner scroll anchor and row box move together on the vertical axis");
    check(controller.next().kind == NestedActionKind::Done && controller.done(),
          "controller finishes once the inner row is visible");

    const auto clipAfter = ancestorClipIntersection(controller.target());
    const auto visibleAfter = visibleNestedBox(controller.target(), controller.resultLocal());
    check(clipAfter && clipAfter->x == 100 && clipAfter->y == 400 &&
          clipAfter->width == 400 && clipAfter->height == 200,
          "ancestor clips are recomputed by intersecting root and mapped child clips");
    check(visibleAfter && *visibleAfter == Box{110, 580, 120, 20},
          "visible rectangle maps the revealed row into root coords inside all clips");
    check(!visibleNestedBox(controller.target(), Box{10, 500, 120, 20}).has_value(),
          "a row left outside the child clip is not drawable");

    // Reacquire helpers: missing identity, ambiguity, name independence.
    NestedPaneLevel expected = target.levels[1];
    const ReacquireResult siblingOnly = resolveRecreatedPane(expected, {siblingListInstance(202)});
    check(siblingOnly.status == ReacquireStatus::Missing && siblingOnly.matches == 0,
          "an identically named sibling list never satisfies the selected identity");
    PaneInstance renamed = selectedListInstance(211);
    renamed.name = L"Completely different display name";
    const ReacquireResult unique = resolveRecreatedPane(expected, {siblingListInstance(202), renamed});
    check(unique.status == ReacquireStatus::Resolved && unique.instance &&
          unique.instance->pane == 211,
          "display names are ignored when identity and local context are unique");
    const ReacquireResult ambiguous =
        resolveRecreatedPane(expected, {selectedListInstance(211), selectedListInstance(213)});
    check(ambiguous.status == ReacquireStatus::Ambiguous && ambiguous.matches == 2 &&
          !ambiguous.instance,
          "two candidates sharing identity and local context are reported ambiguous");

    // Ambiguity pauses with no further movement and never uses the stale handle.
    NestedRevealController pausedController;
    pausedController.start(target, resultLocal);
    const NestedAction pausedMove = pausedController.next();
    check(pausedMove.kind == NestedActionKind::MoveChildIntoView &&
          pausedMove.pane == 100 && pausedMove.dy == 300,
          "second render starts by moving the parent pane");
    check(pausedController.next().kind == NestedActionKind::ReacquireChild &&
          pausedController.target().levels[1].pane == 201,
          "second render awaits child reacquisition with old instance still recorded");
    const ReacquireResult pausedResolve = pausedController.resolveChild(
        {selectedListInstance(211), selectedListInstance(213)});
    check(pausedResolve.status == ReacquireStatus::Ambiguous && pausedController.paused() &&
          pausedController.pauseReason() == NestedPauseReason::AmbiguousChild,
          "ambiguous child recreation pauses the reveal");
    const NestedAction heldMove = pausedController.next();
    check(heldMove.kind == NestedActionKind::Paused &&
          heldMove.pauseReason == NestedPauseReason::AmbiguousChild &&
          heldMove.dx == 0 && heldMove.dy == 0 && heldMove.pane == 0,
          "a paused controller emits no movement and never sends to a stale child handle");
    check(pausedController.target().levels[1].pane == 201 &&
          pausedController.resolveChild({selectedListInstance(211)}).status ==
              ReacquireStatus::Missing,
          "reacquisition reported after a pause cannot silently resume or replace child identity");

    // Missing candidate (document replaced) also pauses without movement.
    NestedRevealController missingController;
    missingController.start(target, resultLocal);
    missingController.next();
    missingController.next();
    PaneInstance newDocument = selectedListInstance(211);
    newDocument.document = 8;
    const ReacquireResult missingResult = missingController.resolveChild({newDocument});
    check(missingResult.status == ReacquireStatus::Missing && missingController.paused() &&
          missingController.pauseReason() == NestedPauseReason::MissingChild &&
          missingController.next().kind == NestedActionKind::Paused,
          "missing recreated child pauses instead of reusing the stale child handle");
}

static void testNestedGeometryAndClipEdges() {
    std::cout << "-- feature 32: ancestor clip edge cases and invalid targets --\n";

    // Scaled local transform maps child clip into root coordinates before intersection.
    NestedTarget scaled;
    NestedPaneLevel root;
    root.pane = 1;
    root.slot = 1;
    root.document = 2;
    root.clip = {0, 0, 1000, 1000};
    root.viewport = {0, 0, 1000, 1000};
    NestedPaneLevel child;
    child.pane = 2;
    child.slot = 2;
    child.document = 3;
    child.clip = {0, 0, 400, 400};
    child.transform = LocalTransform{0.5, 0.5, 100.0, 100.0};
    child.viewport = {100, 100, 200, 200};
    scaled.levels = {root, child};
    const auto scaledClip = ancestorClipIntersection(scaled);
    const auto scaledVisible = visibleNestedBox(scaled, Box{40, 40, 80, 40});
    check(scaled.valid() && scaledClip && *scaledClip == Box{100, 100, 200, 200},
          "scaled child clip is mapped through its local transform before intersecting root clip");
    check(scaledVisible && *scaledVisible == Box{120, 120, 40, 20},
          "inner row box is mapped by the local transform and clipped to ancestor clips");
    check(scrollToReveal(Box{10, 20, 50, 20}, Box{0, 0, 100, 100}) == ScrollDelta{0, 0} &&
          scrollToReveal(Box{150, 20, 50, 20}, Box{0, 0, 100, 100}) == ScrollDelta{100, 0},
          "rows already inside a clip need no scroll; rows past the edge request the residual");

    // A result inside the inner clip but outside an ancestor clip must pause, not draw.
    NestedTarget clipped;
    NestedPaneLevel root2;
    root2.pane = 11;
    root2.slot = 1;
    root2.document = 2;
    root2.clip = {0, 0, 500, 300};
    root2.viewport = {0, 0, 500, 300};
    NestedPaneLevel child2;
    child2.pane = 22;
    child2.slot = 2;
    child2.document = 3;
    child2.context = L"Visible";
    child2.clip = {0, 0, 400, 400};
    child2.viewport = {0, 0, 200, 200};
    clipped.levels = {root2, child2};
    NestedRevealController hidden;
    hidden.start(clipped, Box{0, 350, 100, 20});
    const NestedAction visibleChild = hidden.next();
    check(visibleChild.kind == NestedActionKind::ReacquireChild && visibleChild.level == 1 &&
          visibleChild.pane == 22,
          "an already visible child is reacquired before revealing the inner row");
    PaneInstance childInstance;
    childInstance.pane = 22;
    childInstance.slot = 2;
    childInstance.document = 3;
    childInstance.context = L"Visible";
    childInstance.viewport = {0, 0, 200, 200};
    childInstance.clip = {0, 0, 400, 400};
    const ReacquireResult childResolved = hidden.resolveChild({childInstance});
    check(childResolved.status == ReacquireStatus::Resolved &&
          hidden.stage() == NestedStage::RevealInner,
          "visible child resolves and descends to inner reveal");
    const NestedAction hiddenResult = hidden.next();
    check(hiddenResult.kind == NestedActionKind::Paused &&
          hiddenResult.pauseReason == NestedPauseReason::ResultHiddenByClip &&
          hidden.done() == false && hidden.target().levels[1].scrollAnchor.y == 0,
          "result outside an ancestor clip pauses before drawing and performs no movement");

    // Single-level target reveals directly; empty target is invalid and pauses.
    NestedTarget single;
    NestedPaneLevel only;
    only.pane = 5;
    only.slot = 5;
    only.document = 6;
    only.clip = {0, 0, 400, 200};
    only.viewport = {0, 0, 400, 200};
    single.levels = {only};
    NestedRevealController direct;
    direct.start(single, Box{10, 40, 100, 20});
    check(direct.next().kind == NestedActionKind::Done && direct.done() &&
          direct.resultLocal() == Box{10, 40, 100, 20},
          "a single-level target reveals an already visible result without movement");
    NestedRevealController invalid;
    invalid.start(NestedTarget{}, Box{0, 0, 10, 10});
    const NestedAction invalidAction = invalid.next();
    check(invalidAction.kind == NestedActionKind::Paused &&
          invalidAction.pauseReason == NestedPauseReason::InvalidTarget &&
          invalid.paused() && !invalid.target().valid(),
          "an empty nested target chain pauses as invalid without emitting movement");
    NestedTarget emptyClip = single;
    emptyClip.levels[0].clip = {0, 0, 0, 0};
    NestedRevealController invalidClip;
    invalidClip.start(emptyClip, Box{0, 0, 10, 10});
    check(!emptyClip.valid() && invalidClip.paused() &&
          invalidClip.pauseReason() == NestedPauseReason::InvalidTarget,
          "a level with an empty clip is not a valid nested target");
}

// =============================================================================================
// Feature 33 - copy and interact with the occurrence
// =============================================================================================
static void testCopyMatchLineContextAndVariants() {
    std::cout << "-- feature 33: wrapped/scaled, provider, fuzzy copy and labels --\n";

    // Scaled image: word boxes are scaled through Coordinates; text spans cross two visual lines.
    const Coordinates coords{50, 20, 1600, 800, 800, 800};
    const Box firstWord = coords.desktop(Box{100, 100, 80, 20});
    const Box secondWord = coords.desktop(Box{100, 130, 90, 20});
    check(firstWord == Box{250, 120, 160, 20} && secondWord == Box{250, 150, 180, 20},
          "scaled image word rectangles are scaled per axis independently of text");
    Block intro = makeBlock(10, 5, 1, L"Intro line.");
    Block line1 = makeBlock(1, 5, 1, L"Kinetic",
                            {VisualRef{1, 11, 250, 120, 160, 20}});
    Block line2 = makeBlock(2, 5, 1, L"Energy!",
                            {VisualRef{1, 12, 250, 150, 180, 20}});
    Block outro = makeBlock(3, 5, 1, L"Outro line.");
    DocumentIndex wrapped({intro, line1, line2, outro},
                          {ReadingJoin{1, 2, ReadingJoinKind::SoftWrap}});
    const auto wrappedHits = wrapped.find(L"kinetic energy!");
    check(wrappedHits.size() == 1 && wrappedHits[0].block == 1 &&
          wrappedHits[0].begin == 0 && wrappedHits[0].end == 15,
          "wrapped phrase across two scaled-image rectangles yields one crossing hit");
    OccurrenceSource wrappedSource;
    wrappedSource.pane = 5;
    wrappedSource.segment = 1;
    wrappedSource.hit = wrappedHits[0];
    wrappedSource.query = L"kinetic energy!";
    wrappedSource.ocr = true;
    const CopyResult wrappedMatch = copyMatch(wrapped, wrappedSource);
    check(wrappedMatch.ok && wrappedMatch.text == L"Kinetic Energy!" &&
          wrappedMatch.recognized == L"Kinetic Energy!" &&
          wrappedMatch.label == L"Copy Match" && !wrappedMatch.corrected,
          "Copy Match emits wrapped words in logical order, preserving case and punctuation");
    check(wrappedMatch.text != L"Kinetic\nEnergy!" &&
          wrappedMatch.text != L"KineticEnergy!",
          "wrapped phrase joins visual lines with one space and no duplicated characters");
    const CopyResult wrappedLine = copyLine(wrapped, wrappedSource);
    check(wrappedLine.ok && wrappedLine.text == L"Kinetic\nEnergy!" &&
          wrappedLine.label == L"Copy Line" && wrappedLine.recognized == wrappedLine.text,
          "Copy Line emits the contributing original lines with the line break between them");
    const CopyResult wrappedContext = copyContext(wrapped, wrappedSource, 1, 1);
    check(wrappedContext.ok &&
          wrappedContext.text == L"Intro line.\nKinetic\nEnergy!\nOutro line." &&
          wrappedContext.label == L"Copy Context",
          "Copy Context includes surrounding lines and preserves line breaks");
    const CopyResult tightContext = copyContext(wrapped, wrappedSource, 0, 0);
    check(tightContext.ok && tightContext.text == L"Kinetic\nEnergy!",
          "zero-context Copy Context still emits contributing lines in logical order");

    // Literal hyphen on a wrapped line: retain spelling without inserting a space or line break.
    Block hyphen1 = makeBlock(40, 5, 1, L"con-");
    Block hyphen2 = makeBlock(41, 5, 1, L"tinue");
    DocumentIndex hyphenated({hyphen1, hyphen2},
                             {ReadingJoin{40, 41, ReadingJoinKind::Hyphenated}});
    const auto hyphenHits = hyphenated.find(L"con-tinue");
    OccurrenceSource hyphenSource;
    hyphenSource.pane = 5;
    hyphenSource.hit = hyphenHits.empty() ? Hit{} : hyphenHits[0];
    hyphenSource.query = L"con-tinue";
    const CopyResult hyphenCopy = copyMatch(hyphenated, hyphenSource);
    check(hyphenHits.size() == 1 && hyphenCopy.ok && hyphenCopy.text == L"con-tinue",
          "hyphenated wrap keeps the literal hyphen and original spelling in Copy Match");
    const CopyResult hyphenLine = copyLine(hyphenated, hyphenSource);
    check(hyphenLine.ok && hyphenLine.text == L"con-\ntinue",
          "Copy Line separates the original hyphenated lines with a line break");

    // Exact provider span preserving provider case and punctuation.
    Block provider = makeBlock(20, 6, 9, L"File: Save As \u2014 Report.PDF");
    DocumentIndex providerDoc({provider});
    const auto saveHits = providerDoc.find(L"save as");
    check(saveHits.size() == 1, "provider block finds the folded phrase once");
    OccurrenceSource saveSource;
    saveSource.pane = 6;
    saveSource.provider = 77;
    saveSource.hit = saveHits[0];
    saveSource.query = L"save as";
    const CopyResult saveCopy = copyMatch(providerDoc, saveSource);
    check(saveCopy.ok && saveCopy.text == L"Save As" && saveCopy.label == L"Copy Match",
          "exact provider span copies source case and excludes surrounding text");
    const auto reportHits = providerDoc.find(L"report.pdf");
    OccurrenceSource reportSource = saveSource;
    reportSource.hit = reportHits[0];
    reportSource.query = L"report.pdf";
    const CopyResult reportCopy = copyMatch(providerDoc, reportSource);
    check(reportHits.size() == 1 && reportCopy.ok && reportCopy.text == L"Report.PDF",
          "provider copy preserves punctuation and internal capitals exactly");
    const CopyResult providerLine = copyLine(providerDoc, saveSource);
    check(providerLine.ok && providerLine.text == L"File: Save As \u2014 Report.PDF",
          "Copy Line returns the complete original provider line");
    const CopyResult providerExactCorrected = copyMatch(providerDoc, saveSource, true);
    check(providerExactCorrected.ok && providerExactCorrected.text == L"Save As" &&
          !providerExactCorrected.corrected && providerExactCorrected.recognized == L"Save As",
          "a non-fuzzy provider hit stays exact when a corrected variant is requested");

    // NFKC expansion maps back to the complete original source spelling.
    Block ligature = makeBlock(25, 6, 1, L"\uFB01le Report");
    DocumentIndex ligatureDoc({ligature});
    const auto ligatureHits = ligatureDoc.find(L"file report");
    OccurrenceSource ligatureSource;
    ligatureSource.pane = 6;
    ligatureSource.hit = ligatureHits.empty() ? Hit{} : ligatureHits[0];
    ligatureSource.query = L"file report";
    const CopyResult ligatureCopy = copyMatch(ligatureDoc, ligatureSource);
    check(ligatureHits.size() == 1 && ligatureCopy.ok &&
          ligatureCopy.text == L"\uFB01le Report",
          "source-span copy keeps the original ligature spelling instead of normalized text");

    // Fuzzy OCR match: recognized spelling available, corrected copy separately labelled.
    Block ocr = makeBlock(30, 7, 1, L"cornputer settings");
    DocumentIndex ocrDoc({ocr});
    OccurrenceSource fuzzySource;
    fuzzySource.pane = 7;
    fuzzySource.hit = Hit{30, 1, 0, 9};
    fuzzySource.query = L"computer";
    fuzzySource.ocr = true;
    fuzzySource.fuzzy = true;
    fuzzySource.corrected = L"computer";
    const CopyResult recognizedCopy = copyMatch(ocrDoc, fuzzySource);
    check(recognizedCopy.ok && recognizedCopy.fuzzy && !recognizedCopy.corrected &&
          recognizedCopy.text == L"cornputer" && recognizedCopy.recognized == L"cornputer" &&
          recognizedCopy.label == L"Copy Match",
          "fuzzy result default copy keeps the recognized OCR spelling available");
    const CopyResult correctedCopy = copyMatch(ocrDoc, fuzzySource, true);
    check(correctedCopy.ok && correctedCopy.fuzzy && correctedCopy.corrected &&
          correctedCopy.text == L"computer" && correctedCopy.recognized == L"cornputer" &&
          correctedCopy.label == L"Copy Corrected Match" &&
          correctedCopy.label != recognizedCopy.label,
          "corrected OCR copy uses the corrected spelling and is labelled separately");
    check(recognizedCopy.label == copyActionLabel(CopyAction::CopyMatch, false) &&
          correctedCopy.label == copyActionLabel(CopyAction::CopyMatch, true) &&
          copyActionLabel(CopyAction::CopyLine, false) == L"Copy Line" &&
          copyActionLabel(CopyAction::CopyContext, false) == L"Copy Context",
          "copy action labels distinguish match, corrected match, line and context");
    const CopyResult fuzzyLine = copyLine(ocrDoc, fuzzySource);
    const CopyResult fuzzyContext = copyContext(ocrDoc, fuzzySource);
    check(fuzzyLine.ok && fuzzyLine.text == L"cornputer settings" &&
          fuzzyContext.ok && fuzzyContext.text == L"cornputer settings" &&
          !fuzzyLine.corrected && !fuzzyContext.corrected,
          "line and context copies retain recognized source spelling and case");
    OccurrenceSource unresolved = fuzzySource;
    unresolved.hit = Hit{999, 1, 0, 4};
    check(!copyMatch(ocrDoc, unresolved).ok && !copyLine(ocrDoc, unresolved).ok &&
          !copyContext(ocrDoc, unresolved).ok,
          "a hit whose block is gone reports failure instead of copying stale text");
}

static void testFocusControlAndEnterMapping() {
    std::cout << "-- feature 33: Enter navigation vs distinct revalidated focus control --\n";
    check(resultCommandFor(ResultKey::Enter) == ResultCommand::Navigate &&
          resultCommandLabel(resultCommandFor(ResultKey::Enter)) == L"Navigate",
          "ordinary Enter stays dedicated to navigation");
    check(resultCommandFor(ResultKey::FocusControlCommand) == ResultCommand::FocusControl &&
          resultCommandLabel(ResultCommand::FocusControl) == L"Focus Control" &&
          resultCommandLabel(ResultCommand::Navigate) != resultCommandLabel(ResultCommand::FocusControl),
          "focus control is a distinct command and label from Enter navigation");

    ControlIdentity expected{1, 2, 3, 4, 5, 6};
    ControlIdentity previous{9, 8, 7, 6, 5, 4};
    auto liveFor = [](const ControlIdentity& identity, bool focusable = true,
                      bool supported = true, bool enabled = true) {
        LiveControl control;
        control.identity = identity;
        control.focusable = focusable;
        control.supported = supported;
        control.enabled = enabled;
        control.bounds = {10, 20, 100, 24};
        return control;
    };

    FocusState state;
    state.focus(previous);
    const FocusOutcome moved = focusControl(expected, true, {liveFor(expected)}, state);
    check(expected.valid() && moved.status == FocusOutcomeStatus::Focused &&
          moved.focusMoved && state.hasFocus() && state.focusedElement == 4 &&
          state.hostWindow == 2 && state.focusedRevision == 6 && state.isFocused(expected),
          "matching live control identity moves keyboard focus to the revalidated element");

    ControlIdentity staleRevision = expected;
    staleRevision.revision = 7;
    const FocusOutcome stale = focusControl(expected, true, {liveFor(staleRevision)}, state);
    check(stale.status == FocusOutcomeStatus::StaleIdentity && !stale.focusMoved &&
          state.focusedElement == 4 && state.focusedRevision == 6,
          "a changed revision is stale identity and focus stays where it was");
    ControlIdentity staleWindow = expected;
    staleWindow.window = 99;
    const FocusOutcome staleWin = focusControl(expected, true, {liveFor(staleWindow)}, state);
    check(staleWin.status == FocusOutcomeStatus::StaleIdentity && !staleWin.focusMoved &&
          state.hostWindow == 2 && state.isFocused(expected),
          "a different window instance for the same element is rejected as stale");
    ControlIdentity staleDocument = expected;
    staleDocument.document = 50;
    const FocusOutcome staleDoc = focusControl(expected, true, {liveFor(staleDocument)}, state);
    check(staleDoc.status == FocusOutcomeStatus::StaleIdentity && !staleDoc.focusMoved &&
          state.isFocused(expected),
          "a replaced document identity prevents moving focus to a stale control");

    const FocusOutcome unsupported = focusControl(expected, false, {liveFor(expected)}, state);
    check(unsupported.status == FocusOutcomeStatus::Unsupported && !unsupported.focusMoved &&
          state.isFocused(expected),
          "unsupported controls never receive focus");
    const FocusOutcome disabled = focusControl(expected, true, {liveFor(expected, true, true, false)}, state);
    check(disabled.status == FocusOutcomeStatus::NotFocusable && !disabled.focusMoved &&
          state.isFocused(expected),
          "disabled/non-focusable controls leave focus unchanged");
    const FocusOutcome liveUnsupported =
        focusControl(expected, true, {liveFor(expected, true, false, true)}, state);
    check(liveUnsupported.status == FocusOutcomeStatus::Unsupported &&
          !liveUnsupported.focusMoved && state.isFocused(expected),
          "control-level unsupported flag rejects the focus action");

    FocusState fresh;
    fresh.focus(previous);
    const FocusOutcome ambiguous =
        focusControl(expected, true, {liveFor(expected), liveFor(expected)}, fresh);
    check(ambiguous.status == FocusOutcomeStatus::Ambiguous && !ambiguous.focusMoved &&
          fresh.focusedElement == 6 && !fresh.isFocused(expected),
          "duplicate matching controls are ambiguous and focus stays unchanged");
    ControlIdentity other = expected;
    other.element = 400;
    const FocusOutcome missing = focusControl(expected, true, {liveFor(other)}, fresh);
    check(missing.status == FocusOutcomeStatus::NotFound && !missing.focusMoved &&
          fresh.focusedElement == 6,
          "a missing control leaves the previous focus untouched");
    const FocusOutcome invalid = focusControl(ControlIdentity{}, true, {}, fresh);
    check(invalid.status == FocusOutcomeStatus::StaleIdentity && !invalid.focusMoved &&
          fresh.focusedElement == 6,
          "an invalid remembered identity cannot move focus");
}

// =============================================================================================
// Feature 34 - multiple open windows
// =============================================================================================
static WindowView windowView(Id process, Id window, Id instance, Id pane, Id document,
                             const std::wstring& title) {
    WindowView view;
    view.target = TargetId{process, window};
    view.instance = instance;
    view.pane = pane;
    view.document = document;
    view.title = title;
    return view;
}

static ScanCompletion completionFor(const ScanJob& job, const WindowView& view,
                                    const std::vector<Block>& blocks,
                                    const std::vector<Box>& regions) {
    ScanCompletion completion;
    completion.sessionId = job.sessionId;
    completion.runToken = job.runToken;
    completion.target = view.target;
    completion.instance = view.instance;
    completion.pane = view.pane;
    completion.document = view.document;
    completion.blocks = blocks;
    completion.regions = regions;
    return completion;
}

static void testMultipleWindowsFanoutQueueSelectionAndStaleWorkers() {
    std::cout << "-- feature 34: identical titles, independent sessions, queue and stale workers --\n";
    MultiWindowSearch search;
    const WindowView w1 = windowView(1, 101, 1001, 11, 1001, L"Report - Draft");
    const WindowView w2 = windowView(1, 102, 2001, 21, 2001, L"Report - Draft");
    check(w1.title == w2.title && w1.target != w2.target &&
          w1.target.process == w2.target.process && w1.target.window != w2.target.window,
          "two windows with identical titles stay distinct targets");

    const Block w1b1 = makeBlock(1, 11, 1, L"budget plan");
    const Block w2b1 = makeBlock(2, 21, 1, L"budget review");
    const Id s1 = search.openSession(w1, {w1b1});
    const Id s2 = search.openSession(w2, {w2b1});
    check(s1 != 0 && s2 != 0 && s1 != s2 && search.sessions().size() == 2,
          "one independent document session is opened per selected target");
    check(search.openSession(w1, {w1b1}) == s1 && search.sessions().size() == 2,
          "reopening the same selected target reuses its single session");
    check(search.session(s1)->progress == SessionProgress::Pending &&
          search.session(s2)->progress == SessionProgress::Pending &&
          search.session(s1)->hitCount == 0 && search.session(s2)->hitCount == 0,
          "fresh sessions start pending with no query hits");
    WindowView invalidView = w1;
    invalidView.target.window = 0;
    check(search.openSession(invalidView) == 0,
          "a view without a valid target identity cannot open a session");

    const QueryBroadcast broadcast = search.setQuery(L"budget");
    check(broadcast.queryId != 0 && broadcast.text == L"budget" &&
          broadcast.sessionCount == 2 && broadcast.sessionIds.size() == 2,
          "one immutable query is fanned out to both target indexes");
    const auto snap1 = search.session(s1);
    const auto snap2 = search.session(s2);
    check(snap1 && snap2 && snap1->hitCount == 1 && snap2->hitCount == 1 &&
          snap1->queryId == broadcast.queryId && snap2->queryId == broadcast.queryId &&
          snap1->query == L"budget" && snap2->query == L"budget",
          "both windows report hits for the same shared query and query id");
    check(snap1->revision == 2 && snap2->revision == 2 &&
          snap1->queryRevision == 1 && snap2->queryRevision == 1,
          "each session advances its own revision counters once for the query");

    const auto groups = search.groupedResults();
    check(groups.size() == 2 && groups[0].target == w1.target && groups[0].pane == 11 &&
          groups[1].target == w2.target && groups[1].pane == 21 &&
          groups[0].title == w2.title && groups[1].title == w1.title,
          "results are grouped by window and pane despite identical display titles");
    check(groups[0].results.size() == 1 && groups[1].results.size() == 1 &&
          groups[0].results[0].text == L"budget" && groups[1].results[0].text == L"budget" &&
          !groups[0].results[0].selected && !groups[1].results[0].selected,
          "grouped results carry exact block text and independent selection flags");
    const Hit h1 = groups[0].results[0].hit;
    const Hit h2 = groups[1].results[0].hit;
    check(h1.block == 1 && h1.begin == 0 && h1.end == 6 &&
          h2.block == 2 && h2.begin == 0 && h2.end == 6,
          "window results keep their own block identity and span");

    // Activation failure leaves the result pending; retry after restoration succeeds.
    WindowView w1Blocked = w1;
    w1Blocked.canActivate = false;
    search.observeWindow(w1Blocked);
    check(!search.session(s1)->closed,
          "a non-activation observation does not invalidate the target session");
    const SelectResult activationFailed = search.selectResult(s1, h1);
    check(activationFailed.status == SelectStatus::ActivationFailed &&
          activationFailed.pending && !activationFailed.switched &&
          search.hasPendingSelection() && search.pendingHit() &&
          *search.pendingHit() == h1 && search.activeSession() == 0 &&
          !search.session(s1)->selected.has_value() && search.session(s1)->revision == 2,
          "failed activation leaves the result pending without changing selection");
    const auto retryBlocked = search.retryPendingSelection();
    check(retryBlocked && retryBlocked->status == SelectStatus::ActivationFailed &&
          retryBlocked->pending && search.hasPendingSelection(),
          "retry while activation still fails keeps the result pending");

    search.observeWindow(w1);
    check(!search.session(s1)->closed && search.session(s1)->revision == 2,
          "restoring the live window keeps the same session revision");
    const auto retryOk = search.retryPendingSelection();
    check(retryOk && retryOk->status == SelectStatus::Selected && retryOk->switched &&
          !retryOk->pending && !search.hasPendingSelection() &&
          search.activeSession() == s1 && search.session(s1)->selected &&
          *search.session(s1)->selected == h1 && search.session(s1)->revision == 3,
          "successful retry revalidates identity, switches selection and clears pending");
    check(search.session(s2)->revision == 2 && !search.session(s2)->selected.has_value(),
          "selecting in window 1 leaves window 2 revision and selection independent");

    const SelectResult selectW2 = search.selectResult(s2, h2);
    check(selectW2.status == SelectStatus::Selected && selectW2.switched &&
          search.activeSession() == s2 && search.session(s2)->selected &&
          *search.session(s2)->selected == h2 && search.session(s2)->revision == 3,
          "selecting a result in window 2 switches the active session");
    check(search.session(s1)->selected && *search.session(s1)->selected == h1 &&
          search.session(s1)->revision == 3,
          "window 1 keeps its own selected hit and revision when window 2 switches");
    const auto selectedGroups = search.groupedResults();
    check(selectedGroups.size() == 2 && selectedGroups[0].results[0].selected &&
          selectedGroups[1].results[0].selected,
          "grouped results mark each window's independent selected hit");
    const SelectResult badHit = search.selectResult(s2, Hit{999, 1, 0, 6});
    check(badHit.status == SelectStatus::StaleResult && search.activeSession() == s2 &&
          search.session(s2)->selected && *search.session(s2)->selected == h2,
          "a hit outside the current revision is stale and cannot switch selection");

    // Foreground scan queue: minimized window without accessible text stays pending.
    WindowView w1Minimized = w1;
    w1Minimized.minimized = true;
    w1Minimized.accessibleText = false;
    search.observeWindow(w1Minimized);
    const auto job2 = search.beginNextScan();
    check(job2 && job2->sessionId == s2 && job2->target == w2.target &&
          job2->instance == w2.instance && !job2->accessibleText && job2->runToken != 0,
          "a usable window is dispatched while the minimized window stays pending");
    check(!search.beginNextScan().has_value(),
          "only one foreground-dependent scan is dispatched at a time");
    check(search.session(s2)->progress == SessionProgress::Scanning &&
          search.session(s1)->progress == SessionProgress::Pending,
          "dispatched and pending progress stay independent per session");

    check(search.finishScan(completionFor(*job2, w2, {makeBlock(22, 21, 2, L"budget review")},
                                          {Box{1, 2, 3, 4}})) ==
              ScanPublishStatus::Published,
          "the matching worker completion publishes blocks and geometry to its window");
    check(search.session(s2)->progress == SessionProgress::Complete &&
          search.session(s2)->scanned && search.session(s2)->blockCount == 1 &&
          search.session(s2)->hitCount == 1 && search.session(s2)->geometry.size() == 1 &&
          search.session(s2)->geometry[0] == Box{1, 2, 3, 4} &&
          search.session(s2)->revision == 4 && search.session(s2)->indexRevision == 2,
          "window 2 completes with its own revision, index hits and geometry");
    check(search.session(s1)->progress == SessionProgress::Pending &&
          search.session(s1)->geometry.empty() && search.session(s1)->revision == 3 &&
          search.session(s1)->hitCount == 1,
          "window 2 finishing does not change window 1 progress, revisions or geometry");
    check(!search.beginNextScan().has_value() && search.session(s1)->progress == SessionProgress::Pending,
          "minimized window without accessible text stays pending until a usable view");

    search.observeWindow(w1);
    const auto job1 = search.beginNextScan();
    check(job1 && job1->sessionId == s1 && job1->target == w1.target &&
          job1->runToken != 0 && job1->runToken != job2->runToken &&
          search.session(s1)->progress == SessionProgress::Scanning,
          "once the minimized window becomes usable its pending scan is queued next");
    check(!search.beginNextScan().has_value(),
          "no second foreground scan starts while window 1 is scanning");

    // Stale workers from other windows/documents cannot publish geometry.
    ScanCompletion lateS2 = completionFor(*job2, w2, {makeBlock(220, 21, 2, L"budget late")},
                                          {Box{99, 99, 9, 9}});
    check(search.finishScan(lateS2) == ScanPublishStatus::NoActiveRun &&
          search.session(s2)->geometry.size() == 1 &&
          search.session(s2)->geometry[0] == Box{1, 2, 3, 4},
          "a late completion for an already finished scan is rejected without publishing");
    ScanCompletion wrongTarget = completionFor(*job1, w2,
                                                {makeBlock(99, 21, 9, L"budget injected")},
                                                {Box{7, 8, 9, 10}});
    wrongTarget.document = w1.document;
    check(search.finishScan(wrongTarget) == ScanPublishStatus::WrongTarget &&
          search.session(s1)->progress == SessionProgress::Scanning &&
          search.session(s1)->geometry.empty() && search.session(s1)->blockCount == 1 &&
          search.session(s1)->hitCount == 1 &&
          search.session(s2)->geometry.size() == 1 &&
          search.session(s2)->geometry[0] == Box{1, 2, 3, 4},
          "a stale worker from window 2 cannot publish geometry into window 1");
    ScanCompletion wrongDocument = completionFor(*job1, w1,
                                                 {makeBlock(98, 11, 9, L"budget wrong doc")},
                                                 {Box{13, 14, 15, 16}});
    wrongDocument.document = 9999;
    check(search.finishScan(wrongDocument) == ScanPublishStatus::WrongDocument &&
          search.session(s1)->progress == SessionProgress::Scanning &&
          search.session(s1)->geometry.empty() && search.session(s1)->blockCount == 1 &&
          search.session(s1)->hitCount == 1,
          "a completion carrying a different document identity is rejected");
    check(search.finishScan(completionFor(*job1, w1, {makeBlock(11, 11, 2, L"budget tracker")},
                                          {Box{0, 0, 20, 20}})) == ScanPublishStatus::Published,
          "the proper window 1 completion publishes after stale attempts");
    check(search.session(s1)->progress == SessionProgress::Complete &&
          search.session(s1)->geometry.size() == 1 &&
          search.session(s1)->geometry[0] == Box{0, 0, 20, 20} &&
          search.session(s1)->blockCount == 1 && search.session(s1)->revision == 4,
          "window 1 stores only its own published blocks, geometry and revision");

    // Close window 1: its session/result is dead; window 2 is untouched.
    search.closeWindow(w1.target);
    check(search.session(s1)->closed &&
          search.session(s1)->progress == SessionProgress::Closed &&
          !search.session(s2)->closed && search.session(s2)->progress == SessionProgress::Complete,
          "closing one identically titled window retires only that window's session");
    const SelectResult closedSelect = search.selectResult(s1, h1);
    check(closedSelect.status == SelectStatus::TargetChanged && !closedSelect.switched &&
          search.activeSession() == s2 && !search.hasPendingSelection(),
          "a result from the closed window cannot navigate or switch selection");
    const auto groupsAfterClose = search.groupedResults();
    check(groupsAfterClose.size() == 1 && groupsAfterClose[0].target == w2.target &&
          groupsAfterClose[0].pane == 21 && groupsAfterClose[0].results.size() == 1 &&
          !groupsAfterClose[0].results[0].selected,
          "grouped results omit the closed window and retain the surviving window");
    check(!search.beginNextScan().has_value(),
          "no scan is scheduled for the closed window");
    ScanJob closedJob = *job1;
    check(search.finishScan(completionFor(closedJob, w1, {makeBlock(77, 11, 3, L"budget closed")},
                                          {Box{50, 50, 50, 50}})) ==
              ScanPublishStatus::SessionClosed &&
          search.session(s2)->geometry.size() == 1 &&
          search.session(s2)->geometry[0] == Box{1, 2, 3, 4},
          "a worker from the closed window cannot publish into the remaining window");

    // Replace the document in window 2 while a selection is pending on activation failure.
    const Hit h2Current = groupsAfterClose[0].results[0].hit;
    check(h2Current.block == 22, "window 2 now reports the hit from its scanned block");
    WindowView w2Blocked = w2;
    w2Blocked.canActivate = false;
    search.observeWindow(w2Blocked);
    const SelectResult pendingOnW2 = search.selectResult(s2, h2Current);
    check(pendingOnW2.status == SelectStatus::ActivationFailed && pendingOnW2.pending &&
          search.hasPendingSelection() && search.pendingHit() &&
          *search.pendingHit() == h2Current && search.session(s2)->revision == 4,
          "activation failure in window 2 leaves its result pending");
    const Id oldS2Revision = search.session(s2)->revision;
    const Id s3 = search.replaceDocument(w2.target, 2002,
                                         {makeBlock(201, 21, 3, L"budget replacement")});
    check(s3 != 0 && s3 != s2, "document replacement opens a fresh session identity");
    check(search.session(s2)->closed && search.session(s2)->progress == SessionProgress::Closed &&
          search.session(s2)->revision == oldS2Revision,
          "the old-document session is retired with its revision preserved");
    check(search.session(s3)->document == 2002 &&
          search.session(s3)->progress == SessionProgress::Pending &&
          search.session(s3)->blockCount == 1 && search.session(s3)->hitCount == 1 &&
          !search.session(s3)->selected.has_value() && search.session(s3)->revision == 1 &&
          search.session(s3)->queryId == broadcast.queryId &&
          search.session(s3)->query == L"budget",
          "the replacement document gets a fresh session queried by the same immutable query");
    check(!search.hasPendingSelection() && !search.pendingHit() &&
          !search.retryPendingSelection().has_value() && search.activeSession() == 0,
          "replacement retires the pending old-result selection instead of navigating");
    const auto replacedGroups = search.groupedResults();
    check(replacedGroups.size() == 1 && replacedGroups[0].sessionId == s3 &&
          replacedGroups[0].document == 2002 && replacedGroups[0].target == w2.target &&
          replacedGroups[0].pane == 21 && replacedGroups[0].results.size() == 1 &&
          replacedGroups[0].results[0].text == L"budget" &&
          replacedGroups[0].results[0].document == 2002,
          "grouped results expose only the replacement document's fresh result");
    const SelectResult oldH2 = search.selectResult(s2, h2);
    check(oldH2.status == SelectStatus::DocumentChanged && !oldH2.switched &&
          !oldH2.pending && search.activeSession() == 0 &&
          !search.session(s3)->selected.has_value(),
          "the old window result cannot navigate to the replacement document");
    const SelectResult oldHitInNew = search.selectResult(s3, h2);
    check(oldHitInNew.status == SelectStatus::StaleResult && search.activeSession() == 0 &&
          !search.session(s3)->selected.has_value(),
          "an old block/spanned hit is stale in the new document session");

    // New scan in window 2: stale workers from window 1 and the old document never publish.
    WindowView w2Replacement = w2;
    w2Replacement.document = 2002;
    search.observeWindow(w2Replacement);
    check(!search.session(s3)->closed,
          "restoring activation on the replacement document keeps its fresh session");
    const auto job3 = search.beginNextScan();
    check(job3 && job3->sessionId == s3 && job3->target == w2.target &&
          job3->document == 2002 && job3->runToken != 0 &&
          !job3->accessibleText,
          "the replacement document's pending scan is queued next");
    ScanCompletion staleW1Into3 = completionFor(*job3, w1,
                                                {makeBlock(888, 11, 9, L"budget old window")},
                                                {Box{50, 50, 50, 50}});
    staleW1Into3.document = 2002;
    check(search.finishScan(staleW1Into3) == ScanPublishStatus::WrongTarget &&
          search.session(s3)->progress == SessionProgress::Scanning &&
          search.session(s3)->geometry.empty() && search.session(s3)->blockCount == 1 &&
          search.session(s3)->hitCount == 1,
          "a stale worker from the closed window cannot publish into the replacement session");
    ScanCompletion staleOldDocument = completionFor(*job3, w2,
                                                    {makeBlock(777, 21, 9, L"budget old doc")},
                                                    {Box{60, 60, 60, 60}});
    staleOldDocument.document = 2001;
    check(search.finishScan(staleOldDocument) == ScanPublishStatus::WrongDocument &&
          search.session(s3)->geometry.empty() && search.session(s3)->blockCount == 1,
          "a worker from the old document cannot publish geometry into the replacement");
    check(search.finishScan(completionFor(*job2, w2, {makeBlock(222, 21, 9, L"budget old")},
                                          {Box{44, 44, 44, 44}})) ==
              ScanPublishStatus::SessionClosed &&
          search.session(s3)->geometry.empty(),
          "a worker from the retired old-document session cannot publish anywhere");
    check(search.finishScan(completionFor(*job3, w2Replacement,
                                          {makeBlock(202, 21, 4, L"budget approved")},
                                          {Box{9, 9, 9, 9}})) ==
              ScanPublishStatus::Published,
          "the replacement session publishes its own worker completion");
    check(search.session(s3)->progress == SessionProgress::Complete &&
          search.session(s3)->geometry.size() == 1 &&
          search.session(s3)->geometry[0] == Box{9, 9, 9, 9} &&
          search.session(s3)->blockCount == 1 && search.session(s3)->hitCount == 1,
          "replacement session stores fresh blocks, geometry and hits only");
    const auto finalGroups = search.groupedResults();
    check(finalGroups.size() == 1 && finalGroups[0].sessionId == s3 &&
          finalGroups[0].results.size() == 1 && finalGroups[0].results[0].text == L"budget" &&
          finalGroups[0].results[0].hit.block == 202,
          "replacement scan yields the new result for the shared query");
    const Hit h3 = finalGroups[0].results[0].hit;
    const SelectResult selectNew = search.selectResult(s3, h3);
    check(selectNew.status == SelectStatus::Selected && selectNew.switched &&
          search.activeSession() == s3 && search.session(s3)->selected &&
          *search.session(s3)->selected == h3,
          "the replacement document's own result is selectable");
    const SelectResult oldAgain = search.selectResult(s2, h2);
    check(oldAgain.status == SelectStatus::DocumentChanged && search.activeSession() == s3 &&
          search.session(s3)->selected && *search.session(s3)->selected == h3,
          "the old result still cannot navigate or disturb the replacement selection");

    // A recreated target instance (same TargetId/pane/document) invalidates old results too.
    WindowView recreated = w2;
    recreated.instance = 9999;
    recreated.document = 2002;
    search.observeWindow(recreated);
    check(search.session(s3)->closed &&
          search.selectResult(s3, h3).status == SelectStatus::TargetChanged &&
          search.activeSession() == 0,
          "a replaced target instance retires its session and blocks old-result navigation");

    // Accessible-text window can finish even minimized/covered; covered without text stays pending.
    MultiWindowSearch aux;
    WindowView accessibleView = windowView(2, 201, 11, 12, 13, L"Same");
    accessibleView.minimized = true;
    accessibleView.covered = true;
    accessibleView.accessibleText = true;
    WindowView coveredView = windowView(2, 202, 21, 22, 23, L"Same");
    coveredView.covered = true;
    coveredView.accessibleText = false;
    const Id sa = aux.openSession(accessibleView);
    const Id sb = aux.openSession(coveredView);
    const auto ja = aux.beginNextScan();
    check(ja && ja->sessionId == sa && ja->accessibleText &&
          aux.session(sb)->progress == SessionProgress::Pending,
          "a minimized/covered window with accessible text can be scanned without a usable view");
    check(aux.finishScan(completionFor(*ja, accessibleView, {}, {Box{1, 1, 1, 1}})) ==
              ScanPublishStatus::Published &&
          aux.session(sa)->geometry.size() == 1 &&
          aux.session(sb)->progress == SessionProgress::Pending,
          "accessible-text scan publishes only to its own session");
    check(!aux.beginNextScan().has_value() && aux.session(sb)->progress == SessionProgress::Pending,
          "a covered window without accessible text stays pending");
    WindowView uncovered = coveredView;
    uncovered.covered = false;
    aux.observeWindow(uncovered);
    check(!aux.session(sb)->closed &&
          aux.beginNextScan() && aux.session(sb)->progress == SessionProgress::Scanning,
          "the pending covered window is queued once a usable view is restored");
}

int main() {
    testWideTableFrozenSeparatorsAndGrid();
    testWideTableMotionRelocationTraversalAndCorners();
    testNestedSettingsListsRevealAndAmbiguity();
    testNestedGeometryAndClipEdges();
    testCopyMatchLineContextAndVariants();
    testFocusControlAndEnterMapping();
    testMultipleWindowsFanoutQueueSelectionAndStaleWorkers();
    std::cout << (failures ? "FAILED " : "PASSED ") << (total - failures) << "/" << total
              << " checks passed\n";
    return failures ? 1 : 0;
}
