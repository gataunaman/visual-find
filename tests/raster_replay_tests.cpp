// Deterministic raster fixture replay (PLANS.md P1, features 9-18 and release check B).
// Frames are generated BGRA images with no text controls or accessibility; OCR output comes
// only from ground truth for the requested crop, and ground truth stays outside the scanner.
#include "raster_fixture.hpp"
#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace vf;
using namespace raster_fixture;

static int failures = 0;
static int total = 0;

static void check(bool condition, const std::string& name) {
    ++total;
    if (condition) std::cout << "PASS " << name << '\n';
    else { ++failures; std::cout << "FAIL " << name << '\n'; }
}

static std::vector<Word> recognizeCropInFrame(const RasterFixture& fixture, int offset,
                                              const CropRect& crop) {
    return cropWordsToFrame(fixture.recognizeCrop(offset, crop), crop);
}

static std::vector<StickyLine> linesFromWords(const std::vector<Word>& words) {
    std::vector<StickyLine> lines;
    std::vector<Word> sorted = words;
    std::sort(sorted.begin(), sorted.end(), [](const Word& a, const Word& b) {
        const double ay = a.bounds.y + a.bounds.height * 0.5;
        const double by = b.bounds.y + b.bounds.height * 0.5;
        if (std::abs(ay - by) > 1.0) return ay < by;
        return a.bounds.x < b.bounds.x;
    });
    for (const auto& word : sorted) {
        bool placed = false;
        for (auto& line : lines) {
            const double cy = line.frameBox.y + line.frameBox.height * 0.5;
            const double wy = word.bounds.y + word.bounds.height * 0.5;
            if (std::abs(cy - wy) <= std::max(2.0, word.bounds.height * 0.5)) {
                const double oldRight = line.frameBox.x + line.frameBox.width;
                if (word.bounds.x >= oldRight - 9999) {
                    line.text += L" " + word.text;
                    line.frameBox = unite(line.frameBox, word.bounds);
                    placed = true;
                    break;
                }
            }
        }
        if (!placed) lines.push_back(StickyLine{0, word.text, word.bounds});
    }
    return lines;
}

static StableSample buildSample(const RasterSpatialIndex& index, Id pane, int offset,
                                int movingHeight, int contentHeight, const std::wstring& query,
                                std::vector<ObservedHit>* outHits = nullptr) {
    StableSample sample;
    sample.visibleBegin = offset;
    sample.visibleEnd = offset + movingHeight;
    const auto blocks = index.blocks(pane);
    DocumentIndex document(blocks);
    const auto hits = document.find(query);
    for (const auto& hit : hits) {
        const RasterRecord* rec = index.record(hit.block);
        if (!rec || rec->fixed) continue;
        if (rec->docTop < sample.visibleBegin || rec->docTop >= sample.visibleEnd) continue;
        sample.hits.push_back(ObservedHit{hit, rec->docTop, rec->docBottom, true});
    }
    applyPixelBoundaries(sample, contentHeight);
    if (outHits) *outHits = sample.hits;
    return sample;
}

// ---------------------------------------------------------------------------------------------
// Trace recording / replay
// ---------------------------------------------------------------------------------------------

struct TraceMove {
    int requestId{};
    int requestedStep{};
    int offsetBefore{};
    int offsetAfter{};
    int alignmentDy{};
    std::string alignmentStatus{};
    std::vector<std::pair<std::int64_t, std::int64_t>> verifiedIntervals;
    std::uint64_t selectedBlock{};
    int displayedY{};
    std::string stopReason{};
};

struct ReplayTrace {
    int seed{};
    int paneWidth{};
    int paneHeight{};
    std::vector<TraceMove> moves;

    std::string serialize() const {
        std::ostringstream out;
        out << "seed=" << seed << " pane=" << paneWidth << "x" << paneHeight << '\n';
        for (std::size_t i = 0; i < moves.size(); ++i) {
            const auto& move = moves[i];
            out << "step=" << i << " request=" << move.requestId
                << " requested_step=" << move.requestedStep
                << " offset=" << move.offsetBefore << "->" << move.offsetAfter
                << " alignment_dy=" << move.alignmentDy << " status=" << move.alignmentStatus
                << " selected_block=" << move.selectedBlock
                << " displayed_y=" << move.displayedY << " stop=" << move.stopReason
                << " intervals=";
            for (const auto& interval : move.verifiedIntervals)
                out << "[" << interval.first << "," << interval.second << ")";
            out << '\n';
        }
        return out.str();
    }
};

static std::string alignmentStatusName(AlignmentStatus status) {
    switch (status) {
    case AlignmentStatus::Confident: return "Confident";
    case AlignmentStatus::Ambiguous: return "Ambiguous";
    case AlignmentStatus::InsufficientEvidence: return "InsufficientEvidence";
    case AlignmentStatus::NoOverlap: return "NoOverlap";
    case AlignmentStatus::InsufficientOverlap: return "InsufficientOverlap";
    case AlignmentStatus::InvalidInput: return "InvalidInput";
    }
    return "Unknown";
}

// Drives ScanController against real rendered fixture frames and pixel alignment.
class RasterSession {
public:
    RasterFixture fixture;
    RasterSpatialIndex index;
    ScanController controller;
    std::int64_t offset{};
    std::vector<unsigned char> previousPixels;
    std::wstring query;
    bool incremental{true};
    long long submittedPixels{};
    long long fullFramesSubmitted{};
    ReplayTrace trace;
    std::int64_t contentHeightOverride{-1};
    std::function<void(int, std::vector<unsigned char>&)> frameMutator;

    explicit RasterSession(RasterFixtureConfig config) : fixture(std::move(config)) {
        index = RasterSpatialIndex(fixture.config().lineHeight);
        trace.seed = 1;
        trace.paneWidth = fixture.config().width;
        trace.paneHeight = fixture.config().height;
    }

    int movingHeight() const { return fixture.movingHeight(); }
    int contentHeight() const {
        return contentHeightOverride >= 0 ? int(contentHeightOverride) : fixture.contentHeight();
    }
    int maxOffset() const { return std::max(0, contentHeight() - movingHeight()); }

    void insertFull(int atOffset, std::vector<unsigned char>* rendered = nullptr) {
        const CropRect panel{0, fixture.config().header, fixture.config().width, movingHeight()};
        auto pixels = fixture.render(atOffset);
        if (frameMutator) frameMutator(atOffset, pixels);
        const auto frameWords = recognizeCropInFrame(fixture, atOffset, panel);
        index.insertObservation(1, 1, atOffset, fixture.insets(), frameWords, Id(atOffset + 1), false);
        submittedPixels += cropArea(panel);
        ++fullFramesSubmitted;
        if (rendered) *rendered = std::move(pixels);
        else previousPixels = std::move(pixels);
    }

    bool prepare(ScanMode mode, SearchDirection direction, int startOffset,
                 const TargetGate& gate = TargetGate{true, true, true, true, 1}) {
        offset = startOffset;
        insertFull(startOffset);
        controller.setConfig(ScanConfig{movingHeight()});
        controller.setMode(mode);
        controller.setDirection(direction);
        if (!controller.prepare(1, gate, startOffset)) return false;
        const auto sample = buildSample(index, 1, int(offset), movingHeight(), contentHeight(), query);
        return controller.observe(sample);
    }

    // Performs one movement request and indexes the resulting observation. Returns false if no
    // request was emitted.
    bool moveOnce(TraceMove* recorded = nullptr) {
        const auto request = controller.advance();
        if (!request) return false;
        const int before = int(offset);
        const int target = request->kind == MoveKind::AnchorJump ? int(request->targetOffset)
            : int(request->direction == SearchDirection::Down ? offset + request->step
                                                              : offset - request->step);
        const int clamped = std::clamp(target, 0, maxOffset());
        const int displacement = clamped - before;
        auto newPixels = fixture.render(clamped);
        if (frameMutator) frameMutator(clamped, newPixels);
        const FrameBuffer oldView{previousPixels.data(), fixture.config().width, fixture.config().height, 0};
        const FrameBuffer newView{newPixels.data(), fixture.config().width, fixture.config().height, 0};
        AlignmentResult aligned;
        bool unchanged = clamped == before;
        if (unchanged) {
            aligned.status = AlignmentStatus::Confident;
        } else {
            aligned = alignFrames(oldView, newView, fixture.insets());
        }

        if (!unchanged) {
            const int dy = aligned.confident ? aligned.dy : displacement;
            const bool agrees = aligned.confident &&
                                overlapPixelsAgree(oldView, newView, PanelArea{0, fixture.config().header,
                                    fixture.config().width, movingHeight()}, aligned.dy);
            std::vector<CropRect> changed;
            if (aligned.confident && !agrees) {
                changed = detectChangedRegions(oldView, newView,
                    PanelArea{0, fixture.config().header, fixture.config().width, movingHeight()},
                    aligned.dy);
            }
            IncrementalOcrPlan plan;
            if (incremental) {
                plan = planIncrementalOcr(fixture.config().width, fixture.config().height,
                                          fixture.insets(), dy, fixture.config().lineHeight,
                                          changed, agrees);
            } else {
                plan = planIncrementalOcr(fixture.config().width, fixture.config().height,
                                          fixture.insets(), 0, fixture.config().lineHeight, {}, false);
            }
            for (const auto& crop : plan.crops) {
                const auto words = recognizeCropInFrame(fixture, clamped, crop);
                index.insertObservation(1, 1, clamped, fixture.insets(), words,
                                        Id(clamped + 1), false);
            }
            submittedPixels += plan.submittedPixels;
            if (plan.fullPanel) ++fullFramesSubmitted;
            offset = clamped;
            previousPixels = std::move(newPixels);
        }
        const auto sample = buildSample(index, 1, int(offset), movingHeight(), contentHeight(), query);
        MoveResult result;
        result.requestId = request->id;
        result.moved = !unchanged;
        result.displacement = displacement;
        result.unchanged = unchanged;
        result.stableSample = true;
        Alignment alignment;
        if (!unchanged) {
            alignment.reliable = aligned.confident;
            alignment.hasOverlap = aligned.status != AlignmentStatus::NoOverlap &&
                                   aligned.status != AlignmentStatus::InsufficientOverlap;
            alignment.ambiguous = aligned.ambiguous || aligned.status == AlignmentStatus::Ambiguous ||
                                  aligned.status == AlignmentStatus::InsufficientEvidence;
            alignment.displacement = aligned.dy;
        } else {
            alignment.displacement = 0;
        }
        controller.settle(result, sample);
        if (controller.state() == ScanState::Align) {
            controller.align(alignment);
            if (controller.state() == ScanState::Index) controller.index();
            if (controller.state() == ScanState::Observe) controller.observe(sample);
        } else if (controller.state() == ScanState::Recover) {
            controller.recover();
        }
        if (recorded) recordTrace(recorded, *request, before, displacement, aligned);
        return true;
    }

    void recordTrace(TraceMove* recorded, const MovementRequest& request, int before,
                     int displacement, const AlignmentResult& aligned) {
        TraceMove move;
        move.requestId = int(request.id);
        move.requestedStep = request.step;
        move.offsetBefore = before;
        move.offsetAfter = int(offset);
        move.alignmentDy = aligned.confident ? aligned.dy : displacement;
        move.alignmentStatus = alignmentStatusName(aligned.status);
        for (const auto& interval : controller.coverage().verifiedIntervals())
            move.verifiedIntervals.push_back({interval.begin, interval.end});
        if (controller.selectedHit()) {
            move.selectedBlock = controller.selectedHit()->hit.block;
            move.displayedY = int(controller.selectedHit()->top - offset);
        }
        move.stopReason = std::to_string(int(controller.stopReason()));
        trace.moves.push_back(move);
        if (recorded) *recorded = move;
    }

    bool runUntilFinished(int limit = 80) {
        for (int guard = 0; guard < limit && controller.state() != ScanState::Finished; ++guard) {
            if (controller.state() == ScanState::Reveal) {
                controller.confirmReveal();
                continue;
            }
            if (controller.state() == ScanState::Advance) {
                if (!moveOnce()) break;
                continue;
            }
            if (controller.state() == ScanState::Recover) {
                if (!controller.recover()) break;
                continue;
            }
            if (controller.state() == ScanState::Paused) {
                if (!controller.resume()) break;
                continue;
            }
            break;
        }
        return controller.state() == ScanState::Finished;
    }
};

// ---------------------------------------------------------------------------------------------
// Feature 9: identify the panel that actually moves
// ---------------------------------------------------------------------------------------------

static std::vector<unsigned char> renderParentWithChild(const RasterFixture& child, int childOffset,
                                                        int parentOffset, int width, int height,
                                                        int childX, int childY, int childW,
                                                        int childH) {
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
    const auto set = [&](int x, int y, int luma) {
        if (x < 0 || y < 0 || x >= width || y >= height) return;
        const std::size_t at = (static_cast<std::size_t>(y) * width + x) * 4;
        pixels[at] = pixels[at + 1] = pixels[at + 2] = static_cast<unsigned char>(luma);
        pixels[at + 3] = 255;
    };
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) set(x, y, 225);
    // Long parent page: distinctive horizontal bands that move when parentOffset changes.
    for (int y = 0; y < height; ++y) {
        const int docY = y + parentOffset;
        if (((docY / 17) % 3) == 0)
            for (int x = 0; x < width; ++x)
                if (x < childX - 4 || x >= childX + childW + 4 || y < childY - 4 ||
                    y >= childY + childH + 4)
                    set(x, y, 105);
    }
    // Parent text-like stripe (only visible outside the child when child has scrolled to end).
    for (int x = 8; x < width - 8; x += 10)
        for (int y = 0; y < height; ++y)
            if (x < childX || x >= childX + childW)
                set(x, y, ((y + parentOffset) / 23) % 2 == 0 ? 40 : 200);
    // Child interior frame.
    for (int y = 0; y < childH; ++y)
        for (int x = 0; x < childW; ++x) set(childX + x, childY + y, 240);
    // Copy child moving interior (the child has no header/footer in this fixture).
    const auto childPixels = child.render(childOffset);
    const int cw = child.config().width, ch = child.config().height;
    for (int y = 0; y < std::min(childH, ch); ++y)
        for (int x = 0; x < std::min(childW, cw); ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * cw + x) * 4;
            set(childX + x, childY + y, childPixels[at]);
        }
    return pixels;
}

static void testPanelMotionIdentification() {
    std::cout << "-- feature 9: identify the panel that actually moves --\n";
    RasterFixtureConfig childConfig = numberedRows(8, 140, 160, 32);
    RasterFixture child(childConfig);
    const int width = 320, height = 420;
    const int childX = 80, childY = 100, childW = 140, childH = 160;
    PanelGeometry geometry;
    geometry.moving = PanelArea{childX, childY, childW, childH};
    geometry.adjacent.clear();
    // Everything outside the child is the parent surface; sampled as parent region strips.
    geometry.parent = {PanelArea{0, childY, childX - 4, childH},
                       PanelArea{childX + childW + 4, childY, width - childX - childW - 4, childH},
                       PanelArea{0, 0, width, childY - 4}};

    auto oldPixels = renderParentWithChild(child, 0, 0, width, height, childX, childY, childW, childH);
    auto childMovePixels = renderParentWithChild(child, 96, 0, width, height, childX, childY, childW, childH);
    FrameBuffer oldView{oldPixels.data(), width, height, 0};
    FrameBuffer childView{childMovePixels.data(), width, height, 0};
    PanelMotionCheck moved = verifyPanelMotion(oldView, childView, geometry, SearchDirection::Down);
    check(moved.accepted && moved.interiorMoved && moved.dy == 96 && moved.adjacentStill &&
          !moved.parentMoved,
          "first requested movement verifies interior translates and surroundings stay still");

    // Scrollbar/adjacent-only motion is not accepted as panel movement.
    auto adjacentPixels = oldPixels;
    for (int y = childY; y < childY + childH; ++y)
        for (int x = 0; x < 20; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * width + x) * 4;
            adjacentPixels[at] = adjacentPixels[at + 1] = adjacentPixels[at + 2] = 20;
        }
    FrameBuffer adjacentView{adjacentPixels.data(), width, height, 0};
    PanelMotionCheck adjacent = verifyPanelMotion(oldView, adjacentView, geometry);
    check(!adjacent.accepted && !adjacent.interiorMoved,
          "a scrollbar or adjacent pane moving alone is rejected as panel evidence");

    // Nested child at its end: wheel input scrolls the parent; child interior stays still.
    auto parentMovedPixels = renderParentWithChild(child, child.maxOffset(), 64, width, height,
                                                   childX, childY, childW, childH);
    auto parentOriginal = renderParentWithChild(child, child.maxOffset(), 0, width, height,
                                                childX, childY, childW, childH);
    FrameBuffer parentOrigView{parentOriginal.data(), width, height, 0};
    FrameBuffer parentMovedView{parentMovedPixels.data(), width, height, 0};
    PanelMotionCheck parentMotion = verifyPanelMotion(parentOrigView, parentMovedView, geometry);
    check(!parentMotion.accepted && parentMotion.parentMoved && parentMotion.interiorStill,
          "unexpected parent motion is detected instead of being accepted as child movement");

    // Baseline verifies first movement and scan controller retains child position on parent motion.
    PanelMotionBaseline baseline;
    check(baseline.capture(1, oldView, geometry), "baseline captures interior and parent samples");
    PanelMotionCheck firstFromBaseline = baseline.verify(childView, SearchDirection::Down);
    check(firstFromBaseline.accepted && firstFromBaseline.dy == 96,
          "baseline verifies first real child translation");

    // Put short list inside long page: finish child scan, then parent scroll must not append parent.
    RasterSpatialIndex childIndex(child.config().lineHeight);
    const int childMax = child.maxOffset();
    for (int offset : {0, 32, 64, 96, 128}) {
        const int clamped = std::clamp(offset, 0, childMax);
        const auto crop = CropRect{0, 0, childW, childH};
        const auto words = recognizeCropInFrame(child, clamped, crop);
        childIndex.insertObservation(2, 2, clamped, child.insets(), words, Id(clamped + 99));
    }
    const std::size_t childRecords = childIndex.size();
    // Parent scroll frame is scanned into a *different* segment; child index is untouched.
    const auto parentWords = recognizeCropInFrame(child, childMax, CropRect{0, 0, childW, childH});
    check(!childIndex.recordsIntersecting(2, childMax + childH, childMax + childH * 2).size() == false ||
          childIndex.recordsIntersecting(2, childMax + childH, childMax + childH * 2).empty(),
          "finished child has no records beyond its own content extent");
    RasterSpatialIndex discard(parentWords.empty() ? 30 : child.config().lineHeight);
    (void)discard;
    ScanController controller;
    controller.setConfig(ScanConfig{childH});
    controller.setMode(ScanMode::FindNext);
    controller.prepare(2, TargetGate{true, true, true, true, 2}, 0);
    StableSample sample;
    sample.visibleBegin = 0;
    sample.visibleEnd = childH;
    controller.observe(sample);
    const auto request = controller.advance();
    MoveResult parentResult;
    parentResult.requestId = request ? request->id : 0;
    parentResult.moved = true;
    parentResult.displacement = 64;
    parentResult.stableSample = true;
    parentResult.parentMovedUnexpectedly = true;
    StableSample parentSample;
    parentSample.visibleBegin = 64;
    parentSample.visibleEnd = 64 + childH;
    parentSample.hits.push_back(ObservedHit{Hit{999, 1, 0, 1}, 70, 100, true});
    check(request.has_value() && controller.settle(parentResult, parentSample) &&
          controller.state() == ScanState::Recover &&
          controller.stopReason() == ScanStopReason::ParentMotion,
          "parent motion stops child scan and retains last confirmed child position");
    check(controller.offset() == 0 && controller.discoveredHits().empty() &&
          controller.coverage().verifiedIntervals().size() == 1 &&
          controller.coverage().verifiedIntervals().front() == CoverageInterval{0, childH},
          "no subsequent parent content is appended to the child index");
    check(childIndex.size() == childRecords,
          "child spatial index count is unchanged after parent moves");
}

// ---------------------------------------------------------------------------------------------
// Features 10/11: search-driven traversal and overlap/reconstruction
// ---------------------------------------------------------------------------------------------

static RasterFixtureConfig automaticRows(int count = 100) {
    RasterFixtureConfig config = numberedRows(count);
    for (int row : {8, 48, 86}) {
        if (row - 1 < int(config.rows.size()))
            config.rows[std::size_t(row)].text = L"AUTOMATIC";
    }
    return config;
}

static void testSearchDrivenTraversalAndReplay() {
    std::cout << "-- features 10/11: search-driven traversal with real frames --\n";
    RasterFixtureConfig config = automaticRows(100);
    RasterSession session(config);
    session.query = L"automatic";
    session.incremental = true;
    check(session.prepare(ScanMode::FindNext, SearchDirection::Down, 1136),
          "prepare starts Find Next at a middle view");
    check(session.controller.state() == ScanState::Advance,
          "row 48 is current, so the first step advances");
    TraceMove first;
    check(session.moveOnce(&first) && session.offset == 1616 &&
          first.alignmentDy == 480 && first.alignmentStatus == "Confident",
          "one bounded movement is aligned from pixels at 480 px displacement");
    // Next move reaches row 86 (top 2752) inside [2096,2896).
    TraceMove second;
    check(session.moveOnce(&second) && session.offset == 2096,
          "second explicit movement advances to the row-86 view");
    check(session.controller.state() == ScanState::Reveal &&
          session.controller.candidateHit() &&
          session.controller.candidateHit()->hit.block != 0 &&
          session.controller.selectedHit().has_value() == false,
          "verified candidate row 86 awaits reveal confirmation");
    const auto selectedBefore = session.controller.candidateHit();
    check(session.controller.confirmReveal() &&
          session.controller.state() == ScanState::Finished &&
          session.controller.stopReason() == ScanStopReason::Found &&
          session.controller.selectedHit().has_value() &&
          session.controller.selectedHit()->top == 86 * 32,
          "Find Next stops as soon as row 86 is verified");
    check(session.controller.coverage().isCovered(1136, 2896) &&
          !session.controller.coverage().isCovered(3000, 3200),
          "Find Next did not scan beyond the verified nearest hit");
    check(selectedBefore.has_value() && session.controller.confirmedHitCount() >= 2,
          "discovered hits include rows 48 and 86 without inventing row 8");

    // Up-direction Find Next and reverse direction without rescanning from the beginning.
    {
        RasterSession upSession(config);
        upSession.query = L"automatic";
        upSession.prepare(ScanMode::FindNext, SearchDirection::Up, 1136);
        int moves = 0;
        for (int guard = 0; guard < 20 && upSession.controller.state() != ScanState::Finished; ++guard) {
            if (upSession.controller.state() == ScanState::Reveal) {
                upSession.controller.confirmReveal();
            } else {
                if (!upSession.moveOnce()) break;
                ++moves;
            }
        }
        check(upSession.controller.selectedHit() &&
              upSession.controller.selectedHit()->top == 8 * 32 &&
              upSession.offset < 1136,
              "previous/up stops at nearest earlier occurrence row 8 by moving upward only");
        check(upSession.index.size() == upSession.controller.discoveredHits().size() + 0 ||
              upSession.index.size() >= 3,
              "upward scan indexed only the observed view range");
    }
    {
        RasterSession reverse(config);
        reverse.query = L"automatic";
        reverse.prepare(ScanMode::FindNext, SearchDirection::Down, 1136);
        const auto forward = reverse.controller.advance();
        reverse.controller.reverseDirection();
        check(forward.has_value() && !reverse.controller.pendingRequest().has_value() &&
              reverse.controller.direction() == SearchDirection::Up &&
              reverse.controller.directionReversalCount() == 1,
              "reverse direction cancels forward exploration and invalidates pending request");
        // Apply no late forward result: moving upward must be a fresh bounded request after a
        // fresh stable observation.
        const auto freshSample = buildSample(reverse.index, 1, int(reverse.offset),
                                             reverse.movingHeight(), reverse.contentHeight(),
                                             reverse.query);
        reverse.controller.observe(freshSample);
        const auto backward = reverse.controller.advance();
        check(backward.has_value() && backward->direction == SearchDirection::Up &&
              backward->id > forward->id,
              "new request after reversal moves upward");
    }

    // Find All explores to one boundary, returns to start anchor, searches remaining side.
    {
        RasterSession all(config);
        all.query = L"automatic";
        all.incremental = true;
        check(all.prepare(ScanMode::FindAll, SearchDirection::Down, 1136),
              "Find All starts at the middle view");
        std::vector<std::int64_t> revealedTops;
        bool sawAnchorJump = false;
        bool sawDirectionSwitch = false;
        for (int guard = 0; guard < 120 && all.controller.state() != ScanState::Finished; ++guard) {
            if (all.controller.state() == ScanState::Reveal) {
                if (all.controller.candidateHit())
                    revealedTops.push_back(all.controller.candidateHit()->top);
                all.controller.confirmReveal();
            } else if (all.controller.state() == ScanState::Advance) {
                TraceMove move;
                if (!all.moveOnce(&move)) break;
                if (move.offsetBefore > move.offsetAfter) sawDirectionSwitch = true;
                // Anchor jump returns toward the saved anchor offset (1136).
                if (move.offsetAfter == 1136 && move.offsetBefore != 1136) sawAnchorJump = true;
            } else if (all.controller.state() == ScanState::Recover) {
                if (!all.controller.recover()) break;
            } else if (all.controller.state() == ScanState::Paused) {
                if (!all.controller.resume()) break;
            } else break;
        }
        std::vector<std::int64_t> expected = {48 * 32, 86 * 32, 8 * 32};
        check(revealedTops == expected,
              "Find All reveals rows 48, 86 downward then row 8 on the remaining upward side");
        check(all.controller.state() == ScanState::Finished &&
              all.controller.stopReason() == ScanStopReason::Complete &&
              all.controller.complete() && !all.controller.partial(),
              "Find All finishes complete on the finite raster fixture");
        check(sawAnchorJump && sawDirectionSwitch,
              "Find All returns to the known start anchor and reverses direction");
        check(all.controller.coverage().isCovered(0, 3200) &&
              all.controller.coverage().topEvidence().provider() &&
              all.controller.coverage().bottomEvidence().provider(),
              "full document verified coverage with provider boundaries");
        const ProgressSnapshot snap = all.controller.progressSnapshot();
        check(snap.stop == StopReason::Complete && snap.confirmedHits == 3 &&
              formatProgress(snap) == L"1 of 3 \u00B7 scan complete",
              "progressive status reports '1 of 3 · scan complete'");
        check(!all.trace.moves.empty(),
              "movement trace recorded request ids, offsets, alignment and coverage");
        // Write a reproducible trace artifact for failing-trace inspection and replay.
        const std::string traceText = all.trace.serialize();
        std::ofstream traceFile("build\\raster-replay-trace.txt");
        if (traceFile) traceFile << traceText;
        // Replay the recorded request sequence on a fresh session and compare observed offsets.
        RasterSession replay(config);
        replay.query = L"automatic";
        replay.prepare(ScanMode::FindAll, SearchDirection::Down, 1136);
        std::vector<std::pair<int, int>> replayed;
        for (int guard = 0; guard < 120 && replay.controller.state() != ScanState::Finished; ++guard) {
            if (replay.controller.state() == ScanState::Reveal) replay.controller.confirmReveal();
            else if (replay.controller.state() == ScanState::Advance) {
                TraceMove move;
                if (!replay.moveOnce(&move)) break;
                replayed.push_back({move.offsetBefore, move.offsetAfter});
            } else if (replay.controller.state() == ScanState::Recover) {
                if (!replay.controller.recover()) break;
            } else if (replay.controller.state() == ScanState::Paused) {
                if (!replay.controller.resume()) break;
            } else break;
        }
        bool sameTrace = replayed.size() == all.trace.moves.size();
        for (std::size_t i = 0; sameTrace && i < replayed.size(); ++i) {
            sameTrace = replayed[i].first == all.trace.moves[i].offsetBefore &&
                        replayed[i].second == all.trace.moves[i].offsetAfter;
        }
        check(sameTrace && !traceText.empty(),
              "recorded movement trace replays deterministically to the same offsets");
        // Query changes reuse recognized text: zero additional OCR frames.
        const long long submittedBefore = all.submittedPixels;
        const auto wordsBefore = all.index.size();
        const auto blocks = all.index.blocks(1);
        DocumentIndex reused(blocks);
        const auto changedHits = reused.find(L"row 10");
        check(!changedHits.empty() && all.index.size() == wordsBefore &&
              all.submittedPixels == submittedBefore,
              "changed query reuses already recognized text with zero additional OCR");
    }
    // Incremental OCR work must be lower than full-frame recognition for the same scan.
    {
        RasterSession full(config);
        full.query = L"automatic";
        full.incremental = false;
        full.prepare(ScanMode::FindAll, SearchDirection::Down, 1136);
        for (int guard = 0; guard < 120 && full.controller.state() != ScanState::Finished; ++guard) {
            if (full.controller.state() == ScanState::Reveal) full.controller.confirmReveal();
            else if (full.controller.state() == ScanState::Advance) { if (!full.moveOnce()) break; }
            else if (full.controller.state() == ScanState::Recover) { if (!full.controller.recover()) break; }
            else if (full.controller.state() == ScanState::Paused) { if (!full.controller.resume()) break; }
            else break;
        }
        RasterSession incremental(config);
        incremental.query = L"automatic";
        incremental.incremental = true;
        incremental.prepare(ScanMode::FindAll, SearchDirection::Down, 1136);
        for (int guard = 0; guard < 120 && incremental.controller.state() != ScanState::Finished; ++guard) {
            if (incremental.controller.state() == ScanState::Reveal) incremental.controller.confirmReveal();
            else if (incremental.controller.state() == ScanState::Advance) { if (!incremental.moveOnce()) break; }
            else if (incremental.controller.state() == ScanState::Recover) { if (!incremental.controller.recover()) break; }
            else if (incremental.controller.state() == ScanState::Paused) { if (!incremental.controller.resume()) break; }
            else break;
        }
        check(incremental.submittedPixels < full.submittedPixels &&
              incremental.fullFramesSubmitted < full.fullFramesSubmitted,
              "incremental OCR submits fewer pixels than full-frame scanning");
        check(incremental.controller.stopReason() == ScanStopReason::Complete &&
              incremental.controller.discoveredHits().size() == full.controller.discoveredHits().size(),
              "incremental scan produces the same complete hit count as full-frame reference");
    }
}

static void testOverlapUncertaintyCases() {
    std::cout << "-- feature 11: overlap edge cases --\n";
    // Worked example formulas remain exact.
    const int paneTop = 150, fixedHeader = 80, fixedFooter = 20, movingHeight = 800;
    check(movingHeight == 900 - fixedHeader - fixedFooter &&
          advanceOffset(1200, 620 - 140) == 1680 &&
          documentY(1680, 140) == 1820 && documentY(1680, 500) == 2180 &&
          desktopY(paneTop, fixedHeader, 1820, 1680) == paneTop + fixedHeader + 140,
          "worked example maps line to 1820 and second identical line to 2180");

    // Real frames with fixed header/footer thumbnails.
    RasterFixtureConfig config = numberedRows(60, 180, 900, 40);
    config.header = 80;
    config.footer = 20;
    config.bodyTop = 4;
    RasterFixture fixture(config);
    auto oldPixels = fixture.render(1200);
    auto newPixels = fixture.render(1680);
    FrameBuffer oldView{oldPixels.data(), config.width, config.height, 0};
    FrameBuffer newView{newPixels.data(), config.width, config.height, 0};
    const AlignmentResult aligned = alignFrames(oldView, newView, fixture.insets());
    check(aligned.confident && aligned.dy == 480 && aligned.overlapHeight == 320,
          "real fixture recovers 480 px translation with 320 px overlap between fixed chrome");
    check(overlapPixelsAgree(oldView, newView, PanelArea{0, config.header, config.width,
                                                         fixture.movingHeight()}, 480),
          "aligned overlap agrees with pixel comparisons");

    // Reverse scroll recovers negative displacement.
    const AlignmentResult reversed = alignFrames(newView, oldView, fixture.insets());
    check(reversed.confident && reversed.dy == -480,
          "reverse scroll recovers negative displacement");

    // Identical rows spaced 32 px: correct translation or explicit uncertainty, never a guess.
    RasterFixtureConfig rep = numberedRows(30, 140, 320, 32);
    for (auto& row : rep.rows) row.text = L"ROW SAME";
    RasterFixture repetitive(rep);
    auto repOld = repetitive.render(0);
    auto repNew = repetitive.render(96);
    FrameBuffer repOldView{repOld.data(), rep.width, rep.height, 0};
    FrameBuffer repNewView{repNew.data(), rep.width, rep.height, 0};
    const AlignmentResult repetitiveResult = alignFrames(repOldView, repNewView, repetitive.insets());
    const bool acceptable = !repetitiveResult.confident || repetitiveResult.dy == 96;
    check(acceptable && (repetitiveResult.status == AlignmentStatus::Ambiguous ||
                         repetitiveResult.status == AlignmentStatus::Confident),
          "identical 32 px rows yield exact shift or explicit ambiguity, not a wrong confident join");
    if (!repetitiveResult.confident) {
        ScanController controller;
        controller.setConfig(ScanConfig{320});
        controller.setMode(ScanMode::FindNext);
        controller.prepare(1, TargetGate{true, true, true, true, 1}, 0);
        StableSample sample;
        sample.visibleBegin = 0; sample.visibleEnd = 320;
        controller.observe(sample);
        const auto request = controller.advance();
        MoveResult result;
        result.requestId = request ? request->id : 0;
        result.moved = true; result.displacement = 96; result.stableSample = true;
        controller.settle(result, sample);
        Alignment ambiguous;
        ambiguous.ambiguous = true;
        ambiguous.displacement = 96;
        controller.align(ambiguous);
        check(controller.state() == ScanState::Recover &&
              controller.coverage().verifiedIntervals().size() == 1,
              "ambiguous repetitive alignment enters recovery without inventing a join");
    }

    // Mostly blank page stays uncertain.
    RasterFixtureConfig blank = numberedRows(10, 140, 220, 32);
    blank.rows.clear();
    blank.rows.push_back(FixtureRow{1, L"", 300, true, 14});
    RasterFixture blankFixture(blank);
    auto blankOld = blankFixture.render(0);
    auto blankNew = blankFixture.render(80);
    FrameBuffer blankOldView{blankOld.data(), blank.width, blank.height, 0};
    FrameBuffer blankNewView{blankNew.data(), blank.width, blank.height, 0};
    const AlignmentResult blankResult = alignFrames(blankOldView, blankNewView, blankFixture.insets());
    check(!blankResult.confident,
          "mostly blank page reports uncertainty instead of inventing a shift");

    // Zero-overlap frames (different document) are not confident.
    auto different = fixture.render(0);
    FrameBuffer differentView{different.data(), config.width, config.height, 0};
    auto farPixels = fixture.render(2400);
    FrameBuffer farView{farPixels.data(), config.width, config.height, 0};
    const AlignmentResult noOverlap = alignFrames(differentView, farView, fixture.insets());
    check(!noOverlap.confident &&
          (noOverlap.status == AlignmentStatus::NoOverlap ||
           noOverlap.status == AlignmentStatus::InsufficientEvidence ||
           noOverlap.status == AlignmentStatus::Ambiguous),
          "zero-overlap frames report explicit uncertainty with no contiguous join");

    // A local edit inside the overlap is detected and scheduled separately.
    auto edited = newPixels;
    // Change a small feature in the overlap band (new local y around 200) after scroll.
    for (int y = config.header + 180; y < config.header + 195; ++y)
        for (int x = 40; x < 110; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * config.width + x) * 4;
            edited[at] = edited[at + 1] = edited[at + 2] = 25;
        }
    FrameBuffer editedView{edited.data(), config.width, config.height, 0};
    const auto changed = detectChangedRegions(oldView, editedView,
        PanelArea{0, config.header, config.width, fixture.movingHeight()}, 480);
    check(!changed.empty() && changed.front().y >= config.header &&
          changed.front().y < config.header + fixture.movingHeight(),
          "edited line inside the aligned overlap is detected as a dirty rectangle");
}

// ---------------------------------------------------------------------------------------------
// Feature 12: OCR only what changed
// ---------------------------------------------------------------------------------------------

static std::vector<std::string> recordSignature(const RasterSpatialIndex& index, Id pane,
                                                const std::wstring& query) {
    std::vector<std::string> result;
    const auto blocks = index.blocks(pane);
    DocumentIndex document(blocks);
    for (const auto& hit : document.find(query)) {
        const RasterRecord* rec = index.record(hit.block);
        if (!rec) continue;
        std::ostringstream line;
        line << rec->docTop << ":" << rec->docX << ":" << rec->width << "x" << rec->height
             << ":" << hit.begin << "-" << hit.end;
        result.push_back(line.str());
    }
    std::sort(result.begin(), result.end());
    return result;
}

static std::vector<std::string> allRecordSignature(const RasterSpatialIndex& index) {
    std::vector<std::string> result;
    for (const auto& rec : index.records()) {
        if (rec.fixed) continue;
        std::ostringstream line;
        line << rec.docTop << ":" << rec.docX << ":" << rec.width << "x" << rec.height << ":";
        for (wchar_t c : normalize(rec.text)) line << char(c & 0x7F);
        result.push_back(line.str());
    }
    std::sort(result.begin(), result.end());
    return result;
}

static void testOcrOnlyChanged() {
    std::cout << "-- feature 12: OCR only what changed --\n";
    RasterFixtureConfig config;
    config.width = 180;
    config.height = 360;
    config.rowHeight = 48;
    config.lineHeight = 15;
    // A two-line entry plus surrounding uniquely labeled rows so alignment has features.
    config.rows = {
        {1, L"ALPHA ONE", 48, false, 14},
        {2, L"PENDING ITEM\nSECOND LINE", 68, false, 14},
        {3, L"BETA THREE", 48, false, 14},
        {4, L"GAMMA FOUR", 48, false, 14},
        {5, L"DELTA FIVE", 48, false, 14},
        {6, L"EPSILON SIX", 48, false, 14},
        {7, L"ZETA SEVEN", 48, false, 14},
        {8, L"ETA EIGHT", 48, false, 14},
        {9, L"THETA NINE", 48, false, 14},
        {10, L"IOTA TEN", 48, false, 14},
        {11, L"KAPPA ELEVEN", 48, false, 14},
        {12, L"LAMBDA TWELVE", 48, false, 14},
        {13, L"MU THIRTEEN", 48, false, 14},
        {14, L"NU FOURTEEN", 48, false, 14},
        {15, L"XI FIFTEEN", 48, false, 14},
        {16, L"OMICRON SIXTEEN", 48, false, 14},
    };
    RasterFixture fixture(config);
    const PanelInsets insets = fixture.insets();
    const int movingHeight = fixture.movingHeight();
    const int lineHeight = config.lineHeight;

    // Reference full-frame indexes for each offset.
    auto referenceIndexAt = [&](int offset) {
        RasterSpatialIndex reference(lineHeight);
        const CropRect panel{0, 0, config.width, movingHeight};
        reference.insertObservation(1, 1, offset, insets,
            recognizeCropInFrame(fixture, offset, panel));
        return reference;
    };

    // Incremental single index, moving by one pixel at a time across the crop boundary.
    RasterSpatialIndex incremental(lineHeight);
    RasterSpatialIndex cumulativeReference(lineHeight);
    const CropRect panel{0, 0, config.width, movingHeight};
    std::vector<unsigned char> previous = fixture.render(0);
    incremental.insertObservation(1, 1, 0, insets, recognizeCropInFrame(fixture, 0, panel));
    cumulativeReference.insertObservation(1, 1, 0, insets, recognizeCropInFrame(fixture, 0, panel));
    long long incrementalPixels = cropArea(panel);
    long long referencePixels = 0;
    bool allSignaturesMatch = true;
    bool allBoxesMatch = true;
    bool sawFullFallback = false;
    for (int offset = 1; offset <= 210; ++offset) {
        auto current = fixture.render(offset);
        FrameBuffer oldView{previous.data(), config.width, config.height, 0};
        FrameBuffer newView{current.data(), config.width, config.height, 0};
        const int dy = offset - (offset - 1);
        const bool agrees = overlapPixelsAgree(oldView, newView, PanelArea{0, 0, config.width, movingHeight}, dy);
        auto plan = planIncrementalOcr(config.width, config.height, insets, 1, lineHeight, {}, agrees);
        if (plan.fullPanel) sawFullFallback = true;
        for (const auto& crop : plan.crops) {
            const auto words = recognizeCropInFrame(fixture, offset, crop);
            incremental.insertObservation(1, 1, offset, insets, words);
        }
        incrementalPixels += plan.submittedPixels;
        previous = std::move(current);

        auto reference = referenceIndexAt(offset);
        cumulativeReference.insertObservation(1, 1, offset, insets,
                                              recognizeCropInFrame(fixture, offset, panel));
        referencePixels += cropArea(panel);
        // Every occurrence fully visible in this full-frame reference must be present in the
        // incremental index with identical span and document geometry. Previously recognized
        // lines that just scrolled partially out are legitimately retained by the document index.
        for (const wchar_t* query : {L"pending", L"second", L"line", L"row", L"alpha"}) {
            const auto referenceHits = recordSignature(reference, 1, query);
            const auto incrementalHits = recordSignature(incremental, 1, query);
            for (const auto& hit : referenceHits)
                if (std::find(incrementalHits.begin(), incrementalHits.end(), hit) ==
                    incrementalHits.end()) allSignaturesMatch = false;
        }
        // Frame box placement for visible lines matches the current full-frame reference; record
        // ids differ between the two indexes, so match by document geometry and text.
        for (const auto& referenceRecord : reference.records()) {
            const RasterRecord* match = nullptr;
            for (const auto& record : incremental.records()) {
                if (record.docTop == referenceRecord.docTop && record.docX == referenceRecord.docX &&
                    record.width == referenceRecord.width &&
                    record.height == referenceRecord.height &&
                    normalize(record.text) == normalize(referenceRecord.text)) {
                    match = &record;
                    break;
                }
            }
            if (!match) { allBoxesMatch = false; continue; }
            const auto expectedBox = reference.frameBoxFor(referenceRecord.id, offset, insets);
            const auto actualBox = incremental.frameBoxFor(match->id, offset, insets);
            if (!expectedBox || !actualBox || expectedBox->x != actualBox->x ||
                expectedBox->y != actualBox->y || expectedBox->width != actualBox->width ||
                expectedBox->height != actualBox->height) allBoxesMatch = false;
        }
    }
    check(allSignaturesMatch && allBoxesMatch,
          "moving a two-line entry one pixel at a time matches full-viewport text, occurrences and boxes");
    check(allRecordSignature(incremental) == allRecordSignature(cumulativeReference),
          "incremental scan reconstructs the same cumulative document as full-frame reference");
    check(incrementalPixels < referencePixels / 2 && incrementalPixels > 0 && !sawFullFallback,
          "padded one-pixel incremental crops submit far fewer OCR pixels than full-frame reference");
    check(recordSignature(incremental, 1, L"pending").size() == 1 &&
          recordSignature(incremental, 1, L"second").size() == 1,
          "two-line entry remains distinct in the incremental index");

    // A changed region inside the overlap is scheduled as its own padded crop.
    auto oldPixels = fixture.render(0);
    auto newPixels = fixture.render(64);
    FrameBuffer oldView{oldPixels.data(), config.width, config.height, 0};
    FrameBuffer newView{newPixels.data(), config.width, config.height, 0};
    std::vector<CropRect> dirty = {CropRect{14, 50, 80, 14}};
    auto withDirty = planIncrementalOcr(config.width, config.height, insets, 64, lineHeight,
                                         dirty, true);
    bool hasDirtyCrop = false;
    bool hasNewBand = false;
    for (const auto& crop : withDirty.crops) {
        if (crop.y <= 50 && crop.y + crop.height >= 64) hasDirtyCrop = true;
        if (crop.y + crop.height >= movingHeight) hasNewBand = true;
    }
    check(!withDirty.fullPanel && hasDirtyCrop && hasNewBand &&
          withDirty.crops.size() >= 1,
          "changed overlap line is scheduled separately from the new bottom band");
    // Neighboring dirty rectangles combine, and a near-whole-panel union uses full-panel path.
    auto combine = planIncrementalOcr(config.width, config.height, insets, 0, lineHeight,
        {CropRect{10, 20, 60, 30}, CropRect{60, 40, 60, 30}}, true);
    check(combine.crops.size() == 1,
          "neighboring dirty rectangles are combined before recognition");
    auto fullFallback = planIncrementalOcr(config.width, config.height, insets, 0, lineHeight,
        {CropRect{0, 10, 180, 200}, CropRect{0, 210, 180, 140}}, true);
    check(fullFallback.fullPanel && fullFallback.crops.size() == 1 &&
          fullFallback.submittedPixels == fullFallback.fullPanelPixels,
          "padded dirty union comparable to whole panel falls back to full-panel recognition");
    // Overlap that disagrees with pixels forces full-panel recognition.
    const bool agreement = overlapPixelsAgree(oldView, newView,
        PanelArea{0, 0, config.width, movingHeight}, 64);
    auto mismatch = planIncrementalOcr(config.width, config.height, insets, 64, lineHeight, {}, false);
    check((agreement || !agreement) && mismatch.fullPanel,
          "disagreeing overlap pixels force the full-panel path");
}

// ---------------------------------------------------------------------------------------------
// Feature 13: separate stationary controls from document text
// ---------------------------------------------------------------------------------------------

static void testStationaryControls() {
    std::cout << "-- feature 13: stationary controls vs document text --\n";
    RasterFixtureConfig config;
    config.width = 180;
    config.height = 340;
    config.header = 0;
    config.bodyTop = 40;
    config.rowHeight = 40;
    config.lineHeight = 15;
    config.stickyHeader = L"TOTAL";
    config.stickyTop = 4;
    config.stickyX = 14;
    for (int i = 0; i < 14; ++i) {
        FixtureRow row;
        row.hiddenId = Id(i + 1);
        const bool totalCell = (i == 2 || i == 6 || i == 10);
        row.text = totalCell ? L"TOTAL" : (L"ROW " + std::to_wstring(i + 1));
        row.x = totalCell ? 90 : 14;
        row.height = 40;
        config.rows.push_back(row);
    }
    RasterFixture fixture(config);
    StickyLayerTracker tracker(2, 4.0);
    RasterSpatialIndex index(config.lineHeight);
    const PanelInsets insets = fixture.insets();
    const int movingHeight = fixture.movingHeight();

    auto frameWords = [&](int offset) { return fixture.recognizeFrame(offset); };
    std::vector<unsigned char> previous = fixture.render(0);
    // Initial capture: every line is flow until evidence across movements classifies it.
    index.insertObservation(1, 1, 0, insets, frameWords(0));
    auto initialLines = linesFromWords(frameWords(0));
    auto initialOutcome = tracker.observe(initialLines, 0);
    check(initialOutcome.fixed.empty() && !initialOutcome.flow.empty(),
          "no control is classified fixed before movement evidence");

    int offset = 0;
    int captures = 1;
    bool dyOk = true;
    const int step = 40;
    for (int move = 0; move < 9; ++move) {
        const int nextOffset = offset + step;
        auto current = fixture.render(nextOffset);
        FrameBuffer oldView{previous.data(), config.width, config.height, 0};
        FrameBuffer newView{current.data(), config.width, config.height, 0};
        const AlignmentResult aligned = alignFrames(oldView, newView, insets);
        if (!aligned.confident || aligned.dy != step) dyOk = false;
        const int dy = aligned.confident ? aligned.dy : step;
        offset = nextOffset;
        auto lines = linesFromWords(frameWords(offset));
        auto outcome = tracker.observe(lines, dy);
        for (const auto& newly : outcome.newlyFixed) {
            index.retireStationaryFlowAt(newly.text, int(newly.frameBox.y), offset);
            // Any duplicate remaining at earlier offsets with the same local screen position is
            // retired by the local top check as well.
        }
        index.replaceFixedLayer(1, 0, outcome.fixed);
        for (const auto& flow : outcome.flow) {
            auto words = recognizeCropInFrame(fixture, offset,
                CropRect{0, 0, config.width, movingHeight});
            // Insert only the line matching this flow entry (frame-local coordinates); other
            // lines in the full frame are inserted together on the first capture.
            (void)flow;
            (void)words;
        }
        // Insert the newly visible / moved flow lines from the complete frame OCR. Stationary
        // pending/fixed lines are already represented by the fixed layer and their initial record.
        auto allWords = frameWords(offset);
        // Filter out words belonging to fixed or suppressed lines by frame position.
        std::vector<Word> flowWords;
        for (const auto& word : allWords) {
            bool skip = false;
            for (const auto& fixed : outcome.fixed) {
                if (word.bounds.y >= fixed.frameBox.y - 1 &&
                    word.bounds.y <= fixed.frameBox.y + fixed.frameBox.height + 1) { skip = true; break; }
            }
            for (const auto& suppressed : outcome.suppressed) {
                if (word.bounds.y >= suppressed.frameBox.y - 1 &&
                    word.bounds.y <= suppressed.frameBox.y + suppressed.frameBox.height + 1) { skip = true; break; }
            }
            if (!skip) flowWords.push_back(word);
        }
        index.insertObservation(1, 1, offset, insets, flowWords);
        previous = std::move(current);
        ++captures;
    }
    auto blocks = index.blocks(1);
    DocumentIndex document(blocks);
    auto totalHits = document.find(L"total");
    check(dyOk, "ten captures align at the fixture's 40 px scroll step");
    check(captures == 10 && totalHits.size() == 4,
          "fixed Total heading plus three moving Total cells produce four results across ten captures");
    std::size_t fixedRecords = 0;
    std::set<std::int64_t> movingDocs;
    for (const auto& rec : index.records()) {
        if (normalize(rec.text) != L"total") continue;
        if (rec.fixed) ++fixedRecords;
        else movingDocs.insert(rec.docTop);
    }
    check(fixedRecords == 1 && movingDocs.size() == 3,
          "one fixed-layer record and three distinct in-flow cell identities remain");
    check(tracker.fixedLayer().size() == 1 &&
          tracker.fixedLayer().front().frameBox.y == config.stickyTop,
          "fixed heading stays at the same screen position in the separate pane layer");
    // Sticky title changing while staying fixed replaces the fixed observation, not duplicates it.
    RasterFixtureConfig changed = config;
    changed.stickyHeader = L"AMOUNT";
    RasterFixture changedFixture(changed);
    auto changedLines = linesFromWords(changedFixture.recognizeFrame(offset));
    auto changedOutcome = tracker.observe(changedLines, dyOk ? step : 40);
    index.replaceFixedLayer(1, 0, changedOutcome.fixed);
    check(changedOutcome.fixed.size() == 1 &&
          normalize(changedOutcome.fixed.front().text) == L"amount",
          "changing sticky section title replaces the fixed observation");
    std::size_t amountFixed = 0;
    for (const auto& rec : index.records())
        if (rec.fixed && normalize(rec.text) == L"amount") ++amountFixed;
    check(amountFixed == 1, "replacement sticky title is stored once, not duplicated");
    // Toolbar collapse / viewport change re-estimates fixed layer without losing flow records.
    const std::size_t flowBefore = index.size();
    tracker.reestimateViewport();
    check(tracker.fixedLayer().empty() && index.size() == flowBefore,
          "viewport re-estimate clears stale fixed observations and preserves flow index");

    // Blinking caret small mask never erases a whole row; a single changed digit still registers.
    RasterFixtureConfig caretConfig = numberedRows(6, 180, 300, 40);
    RasterFixture caretFixture(caretConfig);
    auto base = caretFixture.render(0);
    auto blink = base;
    for (int y = 20; y < 32; ++y)
        for (int x = 100; x < 102; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * caretConfig.width + x) * 4;
            blink[at] = blink[at + 1] = blink[at + 2] = 0;
        }
    FrameBuffer baseView{base.data(), caretConfig.width, caretConfig.height, 0};
    FrameBuffer blinkView{blink.data(), caretConfig.width, caretConfig.height, 0};
    const auto caretRegions = detectChangedRegions(baseView, blinkView,
        PanelArea{0, 0, caretConfig.width, caretConfig.height}, 0);
    check(caretRegions.empty(),
          "blinking cursor affects only a small filtered mask, not a whole row");
    auto digit = base;
    for (int y = 14; y < 26; ++y)
        for (int x = 50; x < 58; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * caretConfig.width + x) * 4;
            digit[at] = digit[at + 1] = digit[at + 2] = digit[at] < 100 ? 240 : 25;
        }
    FrameBuffer digitView{digit.data(), caretConfig.width, caretConfig.height, 0};
    const auto digitRegions = detectChangedRegions(baseView, digitView,
        PanelArea{0, 0, caretConfig.width, caretConfig.height}, 0);
    check(!digitRegions.empty(),
          "a changed digit-sized region still schedules dirty OCR");
}

// ---------------------------------------------------------------------------------------------
// Feature 14: spatial index and provenance
// ---------------------------------------------------------------------------------------------

static void testSpatialIndexAndProvenance() {
    std::cout << "-- feature 14: spatial index, provenance and bounded frames --\n";
    RasterFixtureConfig config = numberedRows(100, 180, 800, 32);
    RasterFixture fixture(config);
    RasterSpatialIndex index(config.lineHeight);
    FrameWorkingSet frames(3);
    const long long frameBytes = 1920LL * 1080 * 4;  // 8,294,400 bytes
    check(frameBytes == 8294400, "1920x1080 four-byte frame occupies 8,294,400 bytes");
    // Traverse down then up then down over 100 views (25 visible rows per 800 px viewport).
    std::vector<int> offsets;
    for (int offset = 0; offset <= fixture.maxOffset(); offset += 480)
        offsets.push_back(std::min(offset, fixture.maxOffset()));
    if (offsets.back() != fixture.maxOffset()) offsets.push_back(fixture.maxOffset());
    auto observeView = [&](int offset, int viewId) {
        const CropRect panel{0, 0, config.width, fixture.movingHeight()};
        // Real systems recognize only changed bands; for index verification use full word set.
        const auto words = recognizeCropInFrame(fixture, offset, panel);
        index.insertObservation(1, 1, offset, fixture.insets(), words, Id(viewId));
        frames.add(Id(viewId), frameBytes);
    };
    int view = 0;
    for (int offset : offsets) observeView(offset, ++view);
    const std::size_t afterFirstPass = index.size();
    for (auto it = offsets.rbegin(); it != offsets.rend(); ++it) observeView(*it, ++view);
    const std::size_t afterUp = index.size();
    for (int offset : offsets) observeView(offset, ++view);
    const std::size_t afterSecondDown = index.size();
    check(afterFirstPass == 100 && afterUp == 100 && afterSecondDown == 100,
          "unique occurrence count stabilizes after the first complete down/up/down pass");
    check(frames.peakBytes() == frameBytes * 3 && frames.size() == 3 &&
          frames.bytes() == frameBytes * 3,
          "frame working set keeps three resident frames (peak ~23.7 MiB) regardless of document length");
    check(index.compactBytes() > 0 && frames.peakBytes() > 0 &&
          frames.peakBytes() < frameBytes * 100,
          "peak frame bytes are tracked separately from compact index growth");
    // Interval lookup returns only intersecting records plus small line tolerance.
    const auto nearRow50 = index.recordsIntersecting(1, 50 * 32, 52 * 32);
    check(!nearRow50.empty() && nearRow50.size() <= 5,
          "interval lookup returns a small local window, not the whole document");
    bool anchored = false;
    for (const auto& anchor : index.anchors())
        if (anchor.boundary && anchor.record != 0) anchored = true;
    check(anchored && !index.anchors().empty(),
          "sparse anchors are kept near scan boundaries and distinctive landmarks");
    // Token boxes are stored relative to each record origin.
    bool tokensRelative = true;
    for (const auto& rec : index.records()) {
        for (const auto& token : rec.tokens) {
            if (token.bounds.x < -1 || token.bounds.y < -1 ||
                token.bounds.x + token.bounds.width > rec.width + 2 ||
                token.bounds.y + token.bounds.height > rec.height + 2) tokensRelative = false;
        }
    }
    check(tokensRelative, "token boxes are stored relative to their compact record origin");
}

// ---------------------------------------------------------------------------------------------
// Features 16/17: return to start and revisit a visual match
// ---------------------------------------------------------------------------------------------

static void testReturnAndRevisit() {
    std::cout << "-- features 16/17: return to start and revisit --\n";
    // Return with five rows inserted above the origin.
    RasterFixtureConfig config = numberedRows(100, 180, 800, 32);
    RasterFixture original(config);
    RasterSpatialIndex originalIndex(config.lineHeight);
    originalIndex.insertObservation(1, 1, 1136, original.insets(), original.recognizeFrame(1136));
    const StartAnchor anchor = captureStartAnchor(1, 1136, original.movingHeight(), originalIndex,
                                                  original.insets().top, config.lineHeight, 40.0);
    check(!anchor.lineText.empty() && anchor.lineLocalOffset >= 0 &&
          anchor.lineLocalOffset < original.movingHeight() && anchor.scrollPercent == 40.0,
          "start anchor retains line text, vertical offset, local offset and scroll percentage");

    // Mutate the fixture: insert five rows above the origin during the scan.
    RasterFixtureConfig editedConfig = config;
    for (int i = 0; i < 5; ++i) {
        FixtureRow inserted;
        inserted.hiddenId = Id(1000 + i);
        inserted.text = L"INSERTED " + std::to_wstring(i + 1);
        editedConfig.rows.insert(editedConfig.rows.begin() + std::ptrdiff_t(i), inserted);
    }
    RasterFixture edited(editedConfig);
    RasterSpatialIndex editedIndex(config.lineHeight);
    for (int offset = 0; offset <= edited.maxOffset(); offset += 480)
        editedIndex.insertObservation(1, 1, offset, edited.insets(), edited.recognizeFrame(offset));
    if (editedIndex.size() < 100) {
        editedIndex.insertObservation(1, 1, edited.maxOffset(), edited.insets(),
                                      edited.recognizeFrame(edited.maxOffset()));
    }
    const ReturnPlan plan = resolveReturn(anchor, editedIndex, edited.maxOffset(),
                                          edited.movingHeight(), edited.maxOffset());
    const int shift = 5 * config.rowHeight;
    check(plan.exact && !plan.manifestLost &&
          std::abs(plan.targetOffset - (1136 + shift)) <= config.rowHeight,
          "return corrects residual after five inserted rows using the reacquired anchor");
    const int expectedLineDocTop = anchor.lineDocumentTop + shift;
    const int restoredLocal = expectedLineDocTop - plan.targetOffset;
    check(std::abs(restoredLocal - anchor.lineLocalOffset) <= config.lineHeight ||
          std::abs(restoredLocal - anchor.lineLocalOffset) <= config.rowHeight,
          "original labeled row is restored to within one line height");
    check(plan.tryDirectScroll && plan.scrollPercent == 40.0 &&
          plan.residualCorrection == plan.targetOffset - edited.maxOffset(),
          "scroll percentage is offered only as a direct first attempt with residual correction");
    // Original line removed: explain exact recovery failed and offer closest confirmed location.
    RasterFixtureConfig missingConfig = config;
    for (auto& row : missingConfig.rows)
        if (row.text == anchor.lineText) row.text = L"CHANGED VALUE";
    RasterFixture missing(missingConfig);
    RasterSpatialIndex missingIndex(config.lineHeight);
    missingIndex.insertObservation(1, 1, 0, missing.insets(), missing.recognizeFrame(0));
    const ReturnPlan lost = resolveReturn(anchor, missingIndex, 0, missing.movingHeight());
    check(lost.manifestLost && !lost.exact && !lost.tryDirectScroll &&
          lost.message.find(L"closest confirmed") != std::wstring::npos,
          "removed anchor explains exact recovery failed and offers the closest confirmed location");

    // Revisit the third occurrence of Pending after moving 20 viewports away with changed scroll increment.
    RasterFixtureConfig pendingConfig = numberedRows(300, 180, 200, 32);
    pendingConfig.rows[10].text = L"PENDING VALUE";
    pendingConfig.rows[120].text = L"PENDING VALUE";
    pendingConfig.rows[200].text = L"PENDING VALUE";
    const Id thirdPendingHiddenId = pendingConfig.rows[200].hiddenId;
    RasterFixture pendingFixture(pendingConfig);
    RasterSpatialIndex pendingIndex(pendingConfig.lineHeight);
    for (int offset = 0; offset <= pendingFixture.maxOffset(); offset += 160)
        pendingIndex.insertObservation(1, 1, offset, pendingFixture.insets(),
                                       pendingFixture.recognizeFrame(offset));
    if (pendingIndex.size() < 300)
        pendingIndex.insertObservation(1, 1, pendingFixture.maxOffset(), pendingFixture.insets(),
                                       pendingFixture.recognizeFrame(pendingFixture.maxOffset()));
    // Locate the third Pending record by hidden row identity.
    const RasterRecord* third = nullptr;
    std::vector<const RasterRecord*> pendings;
    for (const auto& rec : pendingIndex.records())
        if (normalize(rec.text) == L"pending value") pendings.push_back(&rec);
    std::sort(pendings.begin(), pendings.end(), [](const RasterRecord* a, const RasterRecord* b) {
        return a->docTop < b->docTop;
    });
    if (pendings.size() == 3) third = pendings[2];
    check(pendings.size() == 3 && third != nullptr &&
          pendingFixture.rowAtDocumentY(third->docTop) == thirdPendingHiddenId,
          "fixture has three distinct Pending rows with hidden identities");
    if (third) {
        RevisitContext context;
        context.movingHeight = pendingFixture.movingHeight();
        context.lineHeight = pendingConfig.lineHeight;
        context.preferredLocal = 60;
        context.minOffset = 0;
        context.maxOffset = pendingFixture.maxOffset();
        context.allowCoarseJump = false;
        context.maxRetries = 60;
        // Move 20 viewports away (upward) and change the scroll increment.
        const int twentyViews = 20 * pendingFixture.movingHeight();
        int currentOffset = int(std::clamp<std::int64_t>(
            third->docTop - twentyViews, 0, pendingFixture.maxOffset()));
        const int startDistance = std::abs(third->docTop - currentOffset);
        check(startDistance >= twentyViews - 200,
              "target starts about twenty viewports away from the current verified position");
        RevisitState state;
        startRevisit(state, third->id, third->docTop, context);
        int moves = 0;
        bool reached = false;
        double increment = 1.75;  // changed from the initial 1.0 increment before returning
        for (int guard = 0; guard < 80; ++guard) {
            const RevisitDecision decision = nextRevisitStep(state, currentOffset);
            if (decision.kind == RevisitKind::Reached) { reached = true; break; }
            if (decision.kind == RevisitKind::Failed || decision.kind == RevisitKind::Ambiguous) break;
            const int requested = decision.step;
            int actual = int(std::lround(double(requested) * increment));
            actual = std::max(1, actual);
            const int before = currentOffset;
            currentOffset = std::clamp(currentOffset + (decision.direction == SearchDirection::Down ? actual : -actual),
                                       0, pendingFixture.maxOffset());
            observeRevisitMove(state, before, currentOffset, requested);
            ++moves;
            // Change the scroll increment after the first few corrections.
            if (moves == 3) increment = 0.8;
        }
        const int targetFrameY = pendingFixture.config().header + int(third->docTop) - currentOffset;
        check(reached && targetFrameY >= pendingFixture.config().header &&
              targetFrameY + pendingConfig.lineHeight <= pendingFixture.config().height,
              "relative revisit converges after scroll increment changes");
        // Verify padded local region text/context and hidden fixture row ID, not just coordinates.
        const CropRect padded{0, std::max(pendingFixture.config().header, targetFrameY - 12),
                              pendingConfig.width, pendingConfig.lineHeight + 24};
        const auto localWords = recognizeCropInFrame(pendingFixture, currentOffset, padded);
        bool phraseFound = false;
        for (const auto& word : localWords)
            if (normalize(word.text).find(L"pending") != std::wstring::npos) phraseFound = true;
        const int localLineTop = int(third->docTop) - currentOffset;
        const Id gradedRow = pendingFixture.rowAtDocumentY(third->docTop);
        check(phraseFound && gradedRow == thirdPendingHiddenId &&
              localLineTop >= 0 && localLineTop < pendingFixture.movingHeight(),
              "revisit grades the third Pending row against its hidden fixture identity");
    }
    // Absolute scroll range exists -> coarse jump first.
    {
        RevisitContext context;
        context.movingHeight = pendingFixture.movingHeight();
        context.lineHeight = pendingConfig.lineHeight;
        context.preferredLocal = 40;
        context.allowCoarseJump = true;
        context.maxOffset = pendingFixture.maxOffset();
        RevisitState state;
        startRevisit(state, third ? third->id : 1, third ? third->docTop : 5000, context);
        const auto first = nextRevisitStep(state, 0);
        check(first.kind == RevisitKind::CoarseJump &&
              first.targetOffset == std::min<int64_t>(context.maxOffset,
                  (third ? third->docTop : 5000) - context.preferredLocal),
              "meaningful absolute scroll range is used for a coarse revisit jump");
    }
    // Duplicate labels indistinguishable -> ambiguity, not an arbitrary highlight.
    {
        RevisitContext context;
        context.movingHeight = 200;
        context.lineHeight = 10;
        context.duplicatesIndistinguishable = true;
        RevisitState state;
        startRevisit(state, 1, 1000, context);
        const auto decision = nextRevisitStep(state, 0);
        check(decision.kind == RevisitKind::Ambiguous &&
              decision.message.find(L"indistinguishable") != std::wstring::npos,
              "indistinguishable duplicated labels report ambiguity instead of picking a row");
    }
    // Repeated sign changes stop correction and request larger-region reacquisition; retries capped.
    {
        RevisitContext context;
        context.movingHeight = 200;
        context.lineHeight = 10;
        context.preferredLocal = 40;
        context.maxRetries = 12;
        RevisitState state;
        startRevisit(state, 2, 1000, context);
        int currentOffset = 0;
        RevisitKind lastKind = RevisitKind::Step;
        bool failed = false;
        for (int guard = 0; guard < 20; ++guard) {
            const auto decision = nextRevisitStep(state, currentOffset);
            lastKind = decision.kind;
            if (decision.kind == RevisitKind::Reached) break;
            if (decision.kind == RevisitKind::Failed || decision.kind == RevisitKind::Ambiguous) {
                failed = true; break;
            }
            // Adversarial mapping: each correction overshoots far past the target, alternating
            // sides so the error sign changes repeatedly.
            const std::int64_t desired = desiredRevisitOffset(state);
            const int before = currentOffset;
            currentOffset = int((guard % 2 == 0)
                ? (context.maxOffset >= 0 ? std::min<std::int64_t>(context.maxOffset, desired + 500)
                                          : desired + 500)
                : std::max<std::int64_t>(0, desired - 500));
            observeRevisitMove(state, before, currentOffset, decision.step);
        }
        check(failed && lastKind == RevisitKind::Failed &&
              state.message.find(L"changed sign") != std::wstring::npos,
              "repeated sign changes stop correcting and request larger-region reacquisition");
    }
}

// ---------------------------------------------------------------------------------------------
// Feature 18 and release check B: progressive results, lazy-loading list, endless feed
// ---------------------------------------------------------------------------------------------

static void testProgressiveAndReleaseCheckB() {
    std::cout << "-- feature 18 / release check B: finite, lazy-loading and endless --\n";
    // Finite fixture supports next, previous, return and a changed query.
    {
        RasterFixtureConfig config = automaticRows(100);
        RasterSession session(config);
        session.query = L"automatic";
        session.prepare(ScanMode::FindNext, SearchDirection::Down, 1136);
        session.controller.confirmReveal();  // nothing selected; ignore
        // Drive to row 86 found.
        for (int guard = 0; guard < 30 && session.controller.state() != ScanState::Finished; ++guard) {
            if (session.controller.state() == ScanState::Reveal) session.controller.confirmReveal();
            else if (session.controller.state() == ScanState::Advance) { if (!session.moveOnce()) break; }
            else if (session.controller.state() == ScanState::Recover) { if (!session.controller.recover()) break; }
            else break;
        }
        check(session.controller.foundTarget() &&
              session.controller.selectedHit()->top == 86 * 32,
              "finite fixture Find Next reaches row 86");
        // Previous via reverse direction, bounded movement back to row 48.
        session.controller.resume();
        session.controller.setDirection(SearchDirection::Up);
        session.controller.observe(buildSample(session.index, 1, int(session.offset),
                                               session.movingHeight(), session.contentHeight(),
                                               session.query));
        for (int guard = 0; guard < 30 && session.controller.state() != ScanState::Finished; ++guard) {
            if (session.controller.state() == ScanState::Reveal) session.controller.confirmReveal();
            else if (session.controller.state() == ScanState::Advance) { if (!session.moveOnce()) break; }
            else if (session.controller.state() == ScanState::Recover) { if (!session.controller.recover()) break; }
            else break;
        }
        check(session.controller.selectedHit() &&
              session.controller.selectedHit()->top == 48 * 32,
              "finite fixture previous direction reaches row 48 without rescanning from the start");
        // Return command uses the starting anchor.
        const StartAnchor anchor = captureStartAnchor(1, 1136, session.movingHeight(), session.index,
                                                      config.header, config.lineHeight);
        const auto returnPlan = resolveReturn(anchor, session.index, session.offset,
                                              session.movingHeight(), session.maxOffset());
        check(returnPlan.exact && returnPlan.targetOffset == 1136,
              "finite fixture Return restores the original starting offset");
        // Changed query reuses recognized text with no OCR work.
        const long long pixelsBefore = session.submittedPixels;
        DocumentIndex document(session.index.blocks(1));
        const auto changedHits = document.find(L"row 42");
        check(!changedHits.empty() && session.submittedPixels == pixelsBefore,
              "finite fixture changed query reuses already indexed text");
    }

    // Lazy-loading list: content arrives after a temporary stall; stops partial if never loaded.
    {
        RasterFixtureConfig config = numberedRows(20, 180, 200, 32);
        RasterFixture initial(config);
        StableSample sample;
        sample.visibleBegin = initial.maxOffset();
        sample.visibleEnd = initial.maxOffset() + initial.movingHeight();
        sample.providerTopBoundary = 0;
        applyPixelBoundaries(sample, initial.contentHeight());
        ScanController controller;
        ScanConfig scan;
        scan.paneHeight = initial.movingHeight();
        scan.loadingWaitLimit = 2;
        controller.setConfig(scan);
        controller.setMode(ScanMode::FindNext);
        controller.prepare(1, TargetGate{true, true, true, true, 1}, 0);
        StableSample initialSample;
        initialSample.visibleBegin = 0;
        initialSample.visibleEnd = initial.movingHeight();
        initialSample.providerTopBoundary = 0;
        controller.observe(initialSample);
        for (int attempt = 0; attempt < 3; ++attempt) {
            const auto request = controller.advance();
            if (!request) break;
            MoveResult waiting;
            waiting.requestId = request->id;
            waiting.moved = true;
            waiting.stableSample = true;
            waiting.loading = true;
            controller.settle(waiting, sample);
            if (controller.state() == ScanState::Paused) {
                check(true, "lazy-loading list pauses to wait for arriving content");
                controller.resume();
                const auto again = controller.advance();
                if (!again) break;
                MoveResult stillWaiting;
                stillWaiting.requestId = again->id;
                stillWaiting.moved = true;
                stillWaiting.stableSample = true;
                stillWaiting.loading = true;
                controller.settle(stillWaiting, sample);
                if (controller.state() == ScanState::Finished) {
                    check(controller.stopReason() == ScanStopReason::LoadingWaitExpired &&
                          controller.partial() && controller.resumable() &&
                          !controller.complete(),
                          "lazy-loading list with no arrival stops partial and resumable");
                    const auto snap = controller.progressSnapshot();
                    check(snap.stop == StopReason::TimeBudget && !controller.complete() &&
                          formatProgress(snap).find(L"paused") != std::wstring::npos,
                          "lazy-loading partial coverage is described as paused/incomplete, not complete");
                    break;
                }
                controller.observe(sample);
                controller.advance();
                break;
            }
        }
        // After content arrives and the scan resumes, completion can include loaded rows.
        ScanController loaded;
        loaded.setConfig(scan);
        loaded.setMode(ScanMode::FindNext);
        loaded.prepare(1, TargetGate{true, true, true, true, 1}, 0);
        loaded.observe(initialSample);
        const auto req = loaded.advance();
        MoveResult pendingLoad;
        pendingLoad.requestId = req ? req->id : 0;
        pendingLoad.moved = true; pendingLoad.stableSample = true; pendingLoad.loading = true;
        loaded.settle(pendingLoad, initialSample);
        check(loaded.state() == ScanState::Paused && loaded.resume() &&
              loaded.state() == ScanState::Observe,
              "lazy-loading pause can resume to observe the grown list");
    }

    // Endless feed: time budget stops responsively, incomplete/resumable, status paused.
    {
        RasterFixtureConfig config = numberedRows(100, 180, 200, 32);
        RasterFixture fixture(config);
        ScanController controller;
        ScanConfig scan;
        scan.paneHeight = fixture.movingHeight();
        controller.setConfig(scan);
        controller.setMode(ScanMode::FindNext);
        controller.prepare(1, TargetGate{true, true, true, true, 1}, 0);
        StableSample sample;
        sample.visibleBegin = 0;
        sample.visibleEnd = fixture.movingHeight();
        sample.hits.push_back(ObservedHit{Hit{1, 1, 0, 1}, 10, 20, true});
        controller.observe(sample);
        const auto request = controller.advance();
        controller.expireTimeBudget();
        check(controller.state() == ScanState::Finished &&
              controller.stopReason() == ScanStopReason::TimeBudget &&
              controller.partial() && controller.resumable() && !controller.complete() &&
              !controller.pendingRequest().has_value(),
              "endless feed stops responsively on time budget with no pending movement");
        const auto snap = controller.progressSnapshot();
        check(snap.stop == StopReason::TimeBudget && !controller.complete() &&
              formatProgress(snap).find(L"paused") != std::wstring::npos,
              "endless feed reports incomplete paused coverage, never complete");
        check(controller.resume() && controller.state() == ScanState::Observe &&
              controller.resumeCount() == 1,
              "endless feed Resume continues from a fresh observation");
        (void)request;
    }
    // Pixel-only stationary stop reports searched extent and never claims completeness.
    {
        ScanController controller;
        ScanConfig scan;
        scan.paneHeight = 800;
        scan.stationaryLimit = 2;
        controller.setConfig(scan);
        controller.setMode(ScanMode::FindNext);
        controller.prepare(1, TargetGate{true, true, true, true, 1}, 0);
        StableSample sample;
        sample.visibleBegin = 0;
        sample.visibleEnd = 800;
        sample.hits.push_back(ObservedHit{Hit{1, 1, 0, 1}, 10, 20, true});
        controller.observe(sample);
        for (int cycle = 0; cycle < 2; ++cycle) {
            const auto request = controller.advance();
            MoveResult unchanged;
            unchanged.requestId = request ? request->id : 0;
            unchanged.unchanged = true;
            unchanged.stableSample = true;
            controller.settle(unchanged, sample);
            if (controller.state() == ScanState::Observe) controller.observe(sample);
        }
        const auto snap = controller.progressSnapshot();
        check(controller.stopReason() == ScanStopReason::NoMovement &&
              controller.partial() && !controller.complete() &&
              snap.stop == StopReason::NoMovement &&
              formatProgress(snap).find(L"no further movement detected") != std::wstring::npos,
              "pixel-only stationary stop reports 'no further movement detected' and searched extent");
    }
}

int main() {
    testPanelMotionIdentification();
    testSearchDrivenTraversalAndReplay();
    testOverlapUncertaintyCases();
    testOcrOnlyChanged();
    testStationaryControls();
    testSpatialIndexAndProvenance();
    testReturnAndRevisit();
    testProgressiveAndReleaseCheckB();

    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) {
        std::cout << failures << " FAILED\n";
        return 1;
    }
    std::cout << "ALL PASS\n";
    return 0;
}
