#pragma once
#include "document.hpp"
#include "session.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Target and pane identity
// ---------------------------------------------------------------------------------------------

// Ordered ancestor chain from the top-level pane to the innermost pane. Each level stores the
// stable session-local identity of that element; a replaced pane or child changes its level.
struct PanePath {
    std::vector<Id> levels;
    bool empty() const { return levels.empty(); }
    std::size_t depth() const { return levels.size(); }
    // A usable path has at least one level and no unresolved (zero) level.
    bool valid() const {
        if (levels.empty()) return false;
        for (Id level : levels) if (level == 0) return false;
        return true;
    }
    bool operator==(const PanePath&) const = default;
};

// True when every level of `ancestor` matches the beginning of `descendant` (including equal).
inline bool isAncestorPath(const PanePath& ancestor, const PanePath& descendant) {
    if (ancestor.levels.size() > descendant.levels.size()) return false;
    return std::equal(ancestor.levels.begin(), ancestor.levels.end(), descendant.levels.begin());
}

// The same path without its innermost level; empty for the top-level pane.
inline PanePath parentPanePath(const PanePath& path) {
    PanePath parent = path;
    if (!parent.levels.empty()) parent.levels.pop_back();
    return parent;
}

// A target is never identified by a bare window handle: the process instance, top-level window,
// pane path and session-local element identity all participate in equality.
struct TargetIdentity {
    Id process{};
    Id window{};
    PanePath panes;
    Id element{};
    bool valid() const { return process != 0 && window != 0; }
    bool operator==(const TargetIdentity&) const = default;
};

inline TargetId targetIdOf(const TargetIdentity& identity) {
    return {identity.process, identity.window};
}

enum class TargetChange { None, Initial, ProcessChanged, WindowChanged, PanePathChanged, ElementChanged, IdentityLost };

// Outcome of rechecking a target. `freshRevision` tells the session to open a new target revision
// and discard every previous target's work.
struct TargetCheck {
    bool same{};
    bool freshRevision{};
    std::uint64_t revision{};
    TargetChange change{TargetChange::None};
    std::optional<TargetIdentity> identity;
};

// Keeps the active target identity and opens a fresh monotonic revision whenever the identity is
// first established, changes (including a tab/pane replacement that alters the pane path), or
// cannot be established at all.
class TargetRevisionTracker {
    std::optional<TargetIdentity> current_;
    std::uint64_t revision_{};
public:
    bool hasTarget() const { return current_.has_value(); }
    std::uint64_t revision() const { return revision_; }
    const std::optional<TargetIdentity>& current() const { return current_; }
    TargetId targetId() const {
        return current_ ? targetIdOf(*current_) : TargetId{};
    }

    // Returns a fresh revision for every unestablished/invalid identity, even when no target was
    // previously active. Otherwise an identical identity keeps its revision.
    TargetCheck observe(const std::optional<TargetIdentity>& observed) {
        TargetCheck check;
        if (!observed || !observed->valid()) {
            current_.reset();
            ++revision_;
            check.same = false;
            check.freshRevision = true;
            check.revision = revision_;
            check.change = TargetChange::IdentityLost;
            return check;
        }
        if (!current_) {
            current_ = *observed;
            ++revision_;
            check.freshRevision = true;
            check.revision = revision_;
            check.change = TargetChange::Initial;
            check.identity = current_;
            return check;
        }
        if (*current_ == *observed) {
            check.same = true;
            check.revision = revision_;
            check.identity = current_;
            return check;
        }
        TargetChange change = TargetChange::ElementChanged;
        if (current_->process != observed->process) change = TargetChange::ProcessChanged;
        else if (current_->window != observed->window) change = TargetChange::WindowChanged;
        else if (!(current_->panes == observed->panes)) change = TargetChange::PanePathChanged;
        current_ = *observed;
        ++revision_;
        check.freshRevision = true;
        check.revision = revision_;
        check.change = change;
        check.identity = current_;
        return check;
    }
};

// ---------------------------------------------------------------------------------------------
// Explicit coordinate systems
// ---------------------------------------------------------------------------------------------
// Desktop: signed physical pixels, negative monitor origins allowed.
// Capture: pixels relative to the captured bitmap, scaled per axis from the physical capture.
// Content: pixels relative to a reconstructed pane, i.e. desktop minus the pane's current origin.

struct Point {
    double x{}, y{};
    bool operator==(const Point&) const = default;
};

// Capture (bitmap) -> desktop. Matches vf::Coordinates::desktop for boxes.
inline Point captureToDesktop(const Coordinates& coords, Point point) {
    if (coords.imageWidth <= 0 || coords.imageHeight <= 0) return point;
    const double sx = double(coords.screenWidth) / coords.imageWidth;
    const double sy = double(coords.screenHeight) / coords.imageHeight;
    return {coords.left + point.x * sx, coords.top + point.y * sy};
}

// Desktop -> capture (bitmap). Keeps independent X and Y ratios.
inline Point desktopToCapture(const Coordinates& coords, Point point) {
    if (coords.screenWidth <= 0 || coords.screenHeight <= 0 ||
        coords.imageWidth <= 0 || coords.imageHeight <= 0)
        return point;
    const double sx = double(coords.screenWidth) / coords.imageWidth;
    const double sy = double(coords.screenHeight) / coords.imageHeight;
    return {(point.x - coords.left) / sx, (point.y - coords.top) / sy};
}

inline Box captureToDesktop(const Coordinates& coords, Box box) {
    if (coords.imageWidth <= 0 || coords.imageHeight <= 0) return box;
    return coords.desktop(box);
}

inline Box desktopToCapture(const Coordinates& coords, Box box) {
    if (coords.screenWidth <= 0 || coords.screenHeight <= 0 ||
        coords.imageWidth <= 0 || coords.imageHeight <= 0)
        return box;
    const double sx = double(coords.screenWidth) / coords.imageWidth;
    const double sy = double(coords.screenHeight) / coords.imageHeight;
    return {(box.x - coords.left) / sx, (box.y - coords.top) / sy,
            box.width / sx, box.height / sy};
}

// The current desktop origin of a reconstructed pane. Moving the window changes this origin.
inline Point paneOrigin(const Box& paneDesktop) {
    return {paneDesktop.x, paneDesktop.y};
}

inline Point desktopToContent(Point desktop, const Box& paneDesktop) {
    return {desktop.x - paneDesktop.x, desktop.y - paneDesktop.y};
}

inline Point contentToDesktop(Point content, const Box& paneDesktop) {
    return {content.x + paneDesktop.x, content.y + paneDesktop.y};
}

inline Box desktopToContent(Box desktop, const Box& paneDesktop) {
    return {desktop.x - paneDesktop.x, desktop.y - paneDesktop.y, desktop.width, desktop.height};
}

inline Box contentToDesktop(Box content, const Box& paneDesktop) {
    return {content.x + paneDesktop.x, content.y + paneDesktop.y, content.width, content.height};
}

// ---------------------------------------------------------------------------------------------
// Clipping
// ---------------------------------------------------------------------------------------------

inline Box intersectBox(const Box& a, const Box& b) {
    if (a.width <= 0 || a.height <= 0 || b.width <= 0 || b.height <= 0) return {0, 0, 0, 0};
    const double left = std::max(a.x, b.x);
    const double top = std::max(a.y, b.y);
    const double right = std::min(a.x + a.width, b.x + b.width);
    const double bottom = std::min(a.y + a.height, b.y + b.height);
    if (right <= left || bottom <= top) return {0, 0, 0, 0};
    return {left, top, right - left, bottom - top};
}

// Clips `target` to the intersection of the pane and the currently visible region (monitor or
// work area), both in desktop coordinates. Empty when nothing is visible.
inline std::optional<Box> clipToPaneAndVisible(const Box& target, const Box& paneDesktop,
                                               const Box& visibleDesktop) {
    const Box paneVisible = intersectBox(paneDesktop, visibleDesktop);
    if (paneVisible.width <= 0 || paneVisible.height <= 0) return std::nullopt;
    const Box clipped = intersectBox(target, paneVisible);
    if (clipped.width <= 0 || clipped.height <= 0) return std::nullopt;
    return clipped;
}

// Half-open desktop pixel containment: left/top inclusive, right/bottom exclusive.
inline bool containsPoint(const Box& box, Point point) {
    return box.width > 0 && box.height > 0 &&
           point.x >= box.x && point.x < box.x + box.width &&
           point.y >= box.y && point.y < box.y + box.height;
}

// ---------------------------------------------------------------------------------------------
// Pane candidate selection
// ---------------------------------------------------------------------------------------------

struct PaneCandidate {
    Box desktop{};        // desktop physical pixels (signed)
    PanePath path;        // top-level -> innermost stable identity; empty for a manual rectangle
    bool document{};      // content/document text area
    bool scrollable{};    // independently scrolling pane
    Id element{};         // session-local element identity beneath the pointer (0 if none)

    bool hasIdentity() const { return path.valid(); }
    // A manually drawn rectangle, or any candidate without a pane identity, is never a scroll
    // target even if its flags claim document/scroll support.
    bool useful() const { return hasIdentity() && (document || scrollable); }
    std::size_t depth() const { return path.depth(); }
    bool operator==(const PaneCandidate&) const = default;
};

namespace detail {
inline double paneArea(const Box& box) {
    if (box.width <= 0 || box.height <= 0) return 0;
    return box.width * box.height;
}
}  // namespace detail

// Ordered pane candidates under `pointer`: the smallest useful document/scroll pane first, then
// each of its ancestors outward (innermost to outermost). Candidates without identity, non-useful
// candidates, and candidates outside the pointer are omitted. The first element is the initial
// selection; advancing through the returned indices cycles outward.
inline std::vector<std::size_t> paneChainAt(const std::vector<PaneCandidate>& panes, Point pointer) {
    struct Entry { std::size_t index; double area; std::size_t depth; };
    std::vector<Entry> containing;
    for (std::size_t i = 0; i < panes.size(); ++i) {
        const PaneCandidate& pane = panes[i];
        if (!pane.useful() || !containsPoint(pane.desktop, pointer)) continue;
        const double area = detail::paneArea(pane.desktop);
        if (area <= 0) continue;
        containing.push_back({i, area, pane.depth()});
    }
    if (containing.empty()) return {};

    auto smaller = [](const Entry& a, const Entry& b) {
        if (a.area != b.area) return a.area < b.area;
        if (a.depth != b.depth) return a.depth > b.depth;
        return a.index < b.index;
    };
    const Entry* best = &containing.front();
    for (const Entry& entry : containing) if (smaller(entry, *best)) best = &entry;
    const PanePath chosen = panes[best->index].path;

    std::vector<std::size_t> chain;
    for (const Entry& entry : containing)
        if (isAncestorPath(panes[entry.index].path, chosen))
            chain.push_back(entry.index);
    std::sort(chain.begin(), chain.end(), [&](std::size_t lhs, std::size_t rhs) {
        const PaneCandidate& a = panes[lhs];
        const PaneCandidate& b = panes[rhs];
        if (a.depth() != b.depth()) return a.depth() > b.depth();
        const double areaA = detail::paneArea(a.desktop);
        const double areaB = detail::paneArea(b.desktop);
        if (areaA != areaB) return areaA < areaB;
        return lhs < rhs;
    });
    return chain;
}

// Index of the initially selected pane (front of the chain), or nullopt when the pointer is not
// inside any useful identified pane.
inline std::optional<std::size_t> selectPaneAt(const std::vector<PaneCandidate>& panes, Point pointer) {
    const std::vector<std::size_t> chain = paneChainAt(panes, pointer);
    if (chain.empty()) return std::nullopt;
    return chain.front();
}

}  // namespace vf
