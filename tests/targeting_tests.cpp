#include "../src/targeting.hpp"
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

static bool approx(double a, double b, double eps = 1e-9) {
    return std::fabs(a - b) <= eps;
}
static bool pointApprox(Point a, Point b, double eps = 1e-9) {
    return approx(a.x, b.x, eps) && approx(a.y, b.y, eps);
}
static bool boxApprox(const Box& a, const Box& b, double eps = 1e-9) {
    return approx(a.x, b.x, eps) && approx(a.y, b.y, eps) &&
           approx(a.width, b.width, eps) && approx(a.height, b.height, eps);
}

static void testTargetIdentity() {
    std::cout << "-- target and pane identity --\n";
    const PanePath path{{101, 202, 303}};
    const TargetIdentity target{7, 0x100, path, 55};

    check(path.valid() && path.depth() == 3 && path.levels.front() == 101 && path.levels.back() == 303,
          "pane path is ordered from top-level to innermost with stable level ids");
    check(!PanePath{}.valid() && !PanePath{{101, 0, 303}}.valid(),
          "empty or unresolved pane path has no identity");
    check(isAncestorPath(PanePath{{101, 202}}, path) && isAncestorPath(path, path) &&
          !isAncestorPath(path, PanePath{{101, 202}}),
          "pane path prefix relation identifies ancestors");
    check(parentPanePath(path) == PanePath{{101, 202}} && parentPanePath(parentPanePath(path)) == PanePath{{101}} &&
          parentPanePath(PanePath{{101}}).empty(),
          "parent path drops the innermost level");

    check(target.valid() && target == TargetIdentity{7, 0x100, path, 55},
          "unchanged repeated checks are equal");
    check(target != TargetIdentity{8, 0x100, path, 55},
          "reused top-level HWND by another process is not equal");
    check(target != TargetIdentity{7, 0x200, path, 55},
          "different top-level window HWND is not equal");
    check(target != TargetIdentity{7, 0x100, PanePath{{101, 202, 304}}, 55},
          "replaced pane/child changes pane-path identity and is not equal");
    check(target != TargetIdentity{7, 0x100, PanePath{{101, 202}}, 55},
          "pane-path change is not equal even with the same window");
    check(target != TargetIdentity{7, 0x100, path, 56},
          "different session-local element identity is not equal");
    check(targetIdOf(target) == TargetId{7, 0x100} &&
          targetIdOf(target) != targetIdOf(TargetIdentity{8, 0x100, path, 55}),
          "TargetId carries process and window and distinguishes a reused HWND");
}

static void testTargetRevisions() {
    std::cout << "-- target revision derivation --\n";
    const PanePath path{{101, 202, 303}};
    const TargetIdentity target{7, 0x100, path, 55};
    const TargetIdentity replacedChild{7, 0x100, PanePath{{101, 202, 304}}, 55};

    TargetRevisionTracker tracker;
    check(!tracker.hasTarget() && tracker.revision() == 0 && !tracker.targetId().valid(),
          "tracker starts without a target");

    const TargetCheck first = tracker.observe(target);
    check(first.freshRevision && !first.same && first.revision == 1 &&
          first.change == TargetChange::Initial && tracker.hasTarget() &&
          tracker.current() == target && tracker.targetId() == (TargetId{7, 0x100}),
          "first established identity opens target revision 1");

    const TargetCheck repeat = tracker.observe(target);
    check(repeat.same && !repeat.freshRevision && repeat.revision == 1 &&
          repeat.change == TargetChange::None,
          "repeated identical check keeps the same target revision");

    const TargetCheck panes = tracker.observe(replacedChild);
    check(panes.freshRevision && !panes.same && panes.revision == 2 &&
          panes.change == TargetChange::PanePathChanged && tracker.current() == replacedChild,
          "pane/child replacement opens a fresh target revision");

    const TargetCheck process = tracker.observe(TargetIdentity{8, 0x100, replacedChild.panes, 55});
    check(process.freshRevision && process.revision == 3 &&
          process.change == TargetChange::ProcessChanged &&
          tracker.targetId() == (TargetId{8, 0x100}),
          "reused window handle in another process opens a fresh target revision");

    const TargetCheck element = tracker.observe(TargetIdentity{8, 0x100, replacedChild.panes, 56});
    check(element.freshRevision && element.revision == 4 &&
          element.change == TargetChange::ElementChanged,
          "changed session-local element opens a fresh target revision");

    const TargetCheck lost = tracker.observe(std::nullopt);
    check(lost.freshRevision && !lost.same && lost.revision == 5 &&
          lost.change == TargetChange::IdentityLost && !tracker.hasTarget() &&
          !lost.identity.has_value(),
          "unestablished identity opens a fresh target revision and clears the target");

    const TargetCheck invalid = tracker.observe(TargetIdentity{});
    check(invalid.freshRevision && invalid.revision == 6 &&
          invalid.change == TargetChange::IdentityLost && !tracker.hasTarget(),
          "invalid identity is treated as identity lost with its own fresh revision");

    const TargetCheck again = tracker.observe(target);
    check(again.freshRevision && again.revision == 7 && again.change == TargetChange::Initial &&
          tracker.current() == target,
          "reacquiring a target after loss opens another fresh revision");
}

static void testCoordinateSystems() {
    std::cout << "-- desktop, capture and content coordinates --\n";
    // Monitor left of the primary display, with different rounded bitmap dimensions per axis.
    // screen 1920x1080 -> bitmap 1281x721: sx != sy, as happens after integer dimension rounding.
    const Coordinates coords{-1920, -120, 1920, 1080, 1281, 721};
    const double sx = double(coords.screenWidth) / coords.imageWidth;
    const double sy = double(coords.screenHeight) / coords.imageHeight;
    check(!approx(sx, sy, 1e-6), "capture scaling differs between X and Y after dimension rounding");

    const Point capturePoint{100, 50};
    const Point desktopPoint = captureToDesktop(coords, capturePoint);
    check(pointApprox(desktopPoint, {-1920 + 100 * sx, -120 + 50 * sy}),
          "capture point maps to signed desktop coordinates on a left-side monitor");
    check(desktopPoint.x < 0 && desktopPoint.y < 0, "negative desktop origin is preserved");
    check(pointApprox(desktopToCapture(coords, desktopPoint), capturePoint),
          "desktop point maps back to capture point");
    check(pointApprox(desktopToCapture(coords, Point{-1728, -12}), {128.1, 72.1}),
          "desktop-to-capture uses independent X/Y ratios (192,108 -> 128.1,72.1)");

    const Box captureBox{100, 40, 200, 100};
    const Box desktopBox = captureToDesktop(coords, captureBox);
    check(desktopBox == coords.desktop(captureBox),
          "captureToDesktop box matches existing vf::Coordinates::desktop exactly");
    check(boxApprox(desktopBox, {-1920 + 100 * sx, -120 + 40 * sy, 200 * sx, 100 * sy}),
          "capture box maps to desktop position and scaled extent");
    check(boxApprox(desktopToCapture(coords, desktopBox), captureBox),
          "desktop box maps back to capture box");
    check(boxApprox(desktopToCapture(coords, Box{-1728, -12, 200 * sx, 100 * sy}),
                  {128.1, 72.1, 200, 100}),
          "desktop box inversion uses per-axis scale");

    // Content coordinates relative to a reconstructed pane; moving the window moves the origin.
    const Box pane{100, 50, 800, 600};
    check(paneOrigin(pane) == (Point{100, 50}), "pane origin is its desktop top-left");
    const Point desktopInPane{350, 250};
    const Point content = desktopToContent(desktopInPane, pane);
    check(pointApprox(content, {250, 200}) && pointApprox(contentToDesktop(content, pane), desktopInPane),
          "desktop point converts to pane-relative content point and back");
    const Box desktopBoxInPane{300, 200, 120, 80};
    const Box contentBox = desktopToContent(desktopBoxInPane, pane);
    check(boxApprox(contentBox, {200, 150, 120, 80}) &&
          boxApprox(contentToDesktop(contentBox, pane), desktopBoxInPane),
          "desktop box converts to content box and back");

    const Box movedPane{400, 150, 800, 600};
    check(paneOrigin(movedPane) != paneOrigin(pane), "moving the window changes the pane origin");
    check(pointApprox(desktopToContent(desktopInPane, movedPane), {-50, 100}),
          "same desktop point maps to a different content point after the pane moves");
    check(pointApprox(contentToDesktop(desktopToContent(desktopInPane, movedPane), movedPane),
                    desktopInPane),
          "moved pane offset reverses back to the same desktop point");

    // Full chain desktop -> capture -> content and reverse, with a pane on the left monitor.
    const Box leftPane{-1920, -120, 1920, 1080};
    const Point viaDesktop = captureToDesktop(coords, capturePoint);
    const Point viaContent = desktopToContent(viaDesktop, leftPane);
    check(pointApprox(viaContent, {100 * sx, 50 * sy}),
          "capture -> desktop -> content chain subtracts the current pane origin");
    check(pointApprox(desktopToCapture(coords, contentToDesktop(viaContent, leftPane)), capturePoint),
          "content -> desktop -> capture chain returns the original capture point");
    const Box boxContent = desktopToContent(captureToDesktop(coords, captureBox), leftPane);
    check(boxApprox(contentToDesktop(boxContent, leftPane), desktopBox) &&
          boxApprox(desktopToCapture(coords, contentToDesktop(boxContent, leftPane)), captureBox),
          "capture -> desktop -> content -> desktop -> capture box chain round-trips");
}

static void testClipping() {
    std::cout << "-- clipping to pane and visible region --\n";
    const Box visible{0, 0, 1920, 1080};

    // Pane straddles the left edge of the visible monitor.
    const Box pane{-200, 100, 800, 600};  // x -200..600, y 100..700
    const Box paneVisible = intersectBox(pane, visible);
    check(boxApprox(paneVisible, {0, 100, 600, 600}),
          "pane extending past the monitor is clipped to the visible region");
    const auto clipped = clipToPaneAndVisible(Box{-100, 150, 300, 100}, pane, visible);
    check(clipped.has_value() && boxApprox(*clipped, {0, 150, 200, 100}),
          "target clipped to pane intersection with monitor");
    const auto clippedCorner = clipToPaneAndVisible(Box{500, 600, 400, 300}, pane, visible);
    check(clippedCorner.has_value() && boxApprox(*clippedCorner, {500, 600, 100, 100}),
          "target clipped where it extends past both pane and monitor");
    const auto inside = clipToPaneAndVisible(Box{-50, 200, 100, 100}, pane, visible);
    check(inside.has_value() && boxApprox(*inside, {0, 200, 50, 100}),
          "target partly off-screen is clipped at the visible left edge");
    const auto unchanged = clipToPaneAndVisible(Box{100, 200, 100, 100}, pane, visible);
    check(unchanged.has_value() && boxApprox(*unchanged, {100, 200, 100, 100}),
          "fully visible target inside pane is unchanged");

    check(!clipToPaneAndVisible(Box{-100, 150, 50, 50}, pane, visible).has_value(),
          "target outside the visible portion of the pane has no clipped box");
    check(!clipToPaneAndVisible(Box{700, 150, 50, 50}, pane, visible).has_value(),
          "target outside the pane has no clipped box");
    check(!clipToPaneAndVisible(Box{100, 100, 100, 100}, Box{2000, 100, 400, 400}, visible).has_value(),
          "pane entirely outside the monitor has no visible intersection");
}

static void testPaneCandidates() {
    std::cout << "-- pane candidate selection and cycling --\n";
    const std::vector<PaneCandidate> panes = {
        // 0: top-level page/content area
        PaneCandidate{Box{0, 0, 1600, 900}, PanePath{{1}}, true, false, 0},
        // 1: content pane
        PaneCandidate{Box{100, 100, 1000, 700}, PanePath{{1, 2}}, true, true, 0},
        // 2: innermost independently scrolling list
        PaneCandidate{Box{200, 200, 400, 300}, PanePath{{1, 2, 3}}, true, true, 77},
        // 3: manually drawn rectangle (no pane identity) even though it claims flags
        PaneCandidate{Box{250, 250, 300, 300}, PanePath{}, true, true, 0},
        // 4: separate sibling pane
        PaneCandidate{Box{1200, 700, 300, 150}, PanePath{{1, 4}}, true, true, 0},
        // 5: non-useful decoration/control inside the child
        PaneCandidate{Box{260, 260, 120, 80}, PanePath{{1, 2, 6}}, false, false, 0},
        // 6: unresolved child identity
        PaneCandidate{Box{270, 270, 50, 50}, PanePath{{1, 2, 0}}, true, true, 0},
    };

    check(!panes[3].hasIdentity() && !panes[3].useful(),
          "manually drawn rectangle with no pane identity is not a usable scroll target");
    check(!panes[5].useful() && !panes[6].hasIdentity(),
          "non-useful panes and unresolved identities are rejected");

    const std::vector<std::size_t> chain = paneChainAt(panes, {300, 300});
    check(chain.size() == 3 && chain[0] == 2 && chain[1] == 1 && chain[2] == 0,
          "smallest useful containing pane is first, ancestors follow innermost to outermost");
    check(selectPaneAt(panes, {300, 300}) == 2,
          "initial selection is the innermost useful document/scroll pane");
    check(isAncestorPath(panes[chain[1]].path, panes[chain[0]].path) &&
          isAncestorPath(panes[chain[2]].path, panes[chain[1]].path),
          "cycling order walks parent pane paths outward");
    check(panes[chain[1]].path == parentPanePath(panes[chain[0]].path) &&
          panes[chain[2]].path == parentPanePath(panes[chain[1]].path),
          "successive cycle steps are the direct ancestors");

    const std::vector<std::size_t> middle = paneChainAt(panes, {1050, 750});
    check(middle.size() == 2 && middle[0] == 1 && middle[1] == 0 &&
          selectPaneAt(panes, {1050, 750}) == 1,
          "pointer in the content pane outside the child selects the content pane, then top-level");

    const std::vector<std::size_t> sibling = paneChainAt(panes, {1250, 750});
    check(sibling.size() == 2 && sibling[0] == 4 && sibling[1] == 0 &&
          selectPaneAt(panes, {1250, 750}) == 4,
          "pointer in a sibling pane selects that pane and its ancestor chain");

    check(paneChainAt(panes, {1599, 899}) == std::vector<std::size_t>{0},
          "pointer inside only the top-level pane yields that pane");
    check(paneChainAt(panes, {1600, 450}).empty() && !selectPaneAt(panes, {1600, 450}).has_value(),
          "half-open right/bottom edge excludes the pointer from the pane");
    check(paneChainAt(panes, {600, 500}) == (std::vector<std::size_t>{1, 0}),
          "pointer on child's right/bottom edge falls through to its parent pane");
    check(paneChainAt(panes, {200, 200}) == (std::vector<std::size_t>{2, 1, 0}),
          "pointer on child's top-left inclusive edge is contained");
    check(paneChainAt(panes, {5000, 5000}).empty() && !selectPaneAt(panes, {5000, 5000}).has_value(),
          "pointer outside all panes yields no candidate");
    check(paneChainAt(panes, {-300, 300}).empty(),
          "pointer left of the top-level pane on a negative monitor yields no candidate");

    const std::vector<PaneCandidate> manualOnly = {panes[3]};
    check(paneChainAt(manualOnly, {300, 300}).empty() && !selectPaneAt(manualOnly, {300, 300}).has_value(),
          "a rectangle without pane identity is rejected as a scroll target");
    const std::vector<PaneCandidate> unresolved = {panes[6]};
    check(paneChainAt(unresolved, {280, 280}).empty(),
          "a candidate with an unresolved pane identity is rejected");
}

int main() {
    testTargetIdentity();
    testTargetRevisions();
    testCoordinateSystems();
    testClipping();
    testPaneCandidates();

    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) {
        std::cout << failures << " FAILED\n";
        return 1;
    }
    std::cout << "ALL PASS\n";
    return 0;
}
