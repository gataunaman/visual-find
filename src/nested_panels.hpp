#pragma once
// Pure deterministic models for searching nested panels (PLANS.md feature 32).
// A target is a parent-to-child chain of pane instances with a scroll anchor and local
// transform per level. Revealing descends level by level: expose the child inside its parent,
// reacquire the child after any layout change, then reveal the inner row. Recreated children
// are resolved by stable slot + document identity + local context; ambiguity pauses instead of
// reusing a stale handle. No Win32 handles are stored in the model.
#include "targeting.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// Maps a level's local coordinates into its immediate parent's coordinate system.
struct LocalTransform {
    double scaleX{1.0};
    double scaleY{1.0};
    double translateX{};
    double translateY{};

    Point toParent(Point local) const {
        const double sx = scaleX == 0.0 ? 1.0 : scaleX;
        const double sy = scaleY == 0.0 ? 1.0 : scaleY;
        return {translateX + local.x * sx, translateY + local.y * sy};
    }
    Point fromParent(Point parent) const {
        const double sx = scaleX == 0.0 ? 1.0 : scaleX;
        const double sy = scaleY == 0.0 ? 1.0 : scaleY;
        return {(parent.x - translateX) / sx, (parent.y - translateY) / sy};
    }
    Box toParent(const Box& local) const {
        const double sx = scaleX == 0.0 ? 1.0 : scaleX;
        const double sy = scaleY == 0.0 ? 1.0 : scaleY;
        return {translateX + local.x * sx, translateY + local.y * sy,
                local.width * sx, local.height * sy};
    }
    Box fromParent(const Box& parent) const {
        const double sx = scaleX == 0.0 ? 1.0 : scaleX;
        const double sy = scaleY == 0.0 ? 1.0 : scaleY;
        return {(parent.x - translateX) / sx, (parent.y - translateY) / sy,
                parent.width / sx, parent.height / sy};
    }
    bool operator==(const LocalTransform&) const = default;
};

// One nesting level. `pane` is the live instance identity and may change when the parent
// recreates the child; `slot`, `document` and `context` are the stable identity + local
// context used to resolve that recreation. `viewport` is expressed in the parent's
// coordinates (root coordinates for level 0); `clip` is the visible clip in this level's own
// coordinates. `scrollAnchor` records the last confirmed content scroll offset on both axes.
struct NestedPaneLevel {
    Id pane{};
    Id slot{};
    Id document{};
    std::wstring context;
    Point scrollAnchor{};
    LocalTransform transform{};  // this level's coordinates -> parent coordinates
    Box viewport{};              // pane bounds in parent coords
    Box clip{};                  // visible clip in this pane's own coordinates
    bool operator==(const NestedPaneLevel&) const = default;
};

// Target as an outermost -> innermost chain of pane identities.
struct NestedTarget {
    std::vector<NestedPaneLevel> levels;
    bool empty() const { return levels.empty(); }
    std::size_t depth() const { return levels.size(); }
    bool valid() const {
        if (levels.empty()) return false;
        for (const auto& level : levels)
            if (level.pane == 0 || level.clip.width <= 0 || level.clip.height <= 0) return false;
        return true;
    }
    PanePath paneIds() const {
        PanePath path;
        for (const auto& level : levels) path.levels.push_back(level.pane);
        return path;
    }
    bool containsPane(Id id) const {
        for (const auto& level : levels) if (level.pane == id) return true;
        return false;
    }
    const NestedPaneLevel* levelForPane(Id id) const {
        for (const auto& level : levels) if (level.pane == id) return &level;
        return nullptr;
    }
    bool operator==(const NestedTarget&) const = default;
};

// Scrolls `level` by signed document/scroll delta (positive = content moves left/up).
// The immediate child's placement in this level's coordinates shifts by (-dx,-dy), so both
// its viewport and its transform translation follow the content.
inline void nestedScrollPane(NestedTarget& target, int level, int dx, int dy) {
    if (level < 0 || static_cast<std::size_t>(level) >= target.levels.size()) return;
    NestedPaneLevel& pane = target.levels[static_cast<std::size_t>(level)];
    pane.scrollAnchor.x += dx;
    pane.scrollAnchor.y += dy;
    if (static_cast<std::size_t>(level) + 1 < target.levels.size()) {
        NestedPaneLevel& child = target.levels[static_cast<std::size_t>(level) + 1];
        child.viewport.x -= dx;
        child.viewport.y -= dy;
        child.transform.translateX -= dx;
        child.transform.translateY -= dy;
    }
}

// Maps a box in `level`'s coordinates into root coordinates by composing this level's and all
// ancestors' local transforms.
inline Box nestedMapBoxToRoot(const NestedTarget& target, int level, const Box& box) {
    Box mapped = box;
    for (int i = std::min(level, static_cast<int>(target.levels.size()) - 1); i >= 0; --i)
        mapped = target.levels[static_cast<std::size_t>(i)].transform.toParent(mapped);
    return mapped;
}

// Recomputes the intersection of every ancestor clip after mapping each clip into root
// coordinates through its own and all ancestor transforms. Nullopt when no visible area remains.
inline std::optional<Box> ancestorClipIntersection(const NestedTarget& target) {
    if (target.levels.empty()) return std::nullopt;
    std::optional<Box> clip;
    for (std::size_t i = 0; i < target.levels.size(); ++i) {
        const Box mapped = nestedMapBoxToRoot(target, static_cast<int>(i),
                                              target.levels[i].clip);
        if (mapped.width <= 0.0 || mapped.height <= 0.0) return std::nullopt;
        const Box next = clip ? intersectBox(*clip, mapped) : mapped;
        if (next.width <= 0.0 || next.height <= 0.0) return std::nullopt;
        clip = next;
    }
    return clip;
}

// Final drawable rectangle for an inner-content box: mapped to root coordinates and clipped
// by the freshly intersected ancestor clips. Nullopt when fully hidden.
inline std::optional<Box> visibleNestedBox(const NestedTarget& target, const Box& resultLocal) {
    if (target.levels.empty() || resultLocal.width <= 0.0 || resultLocal.height <= 0.0)
        return std::nullopt;
    const Box root = nestedMapBoxToRoot(target, static_cast<int>(target.levels.size()) - 1,
                                        resultLocal);
    const auto clip = ancestorClipIntersection(target);
    if (!clip) return std::nullopt;
    const Box visible = intersectBox(root, *clip);
    if (visible.width <= 0.0 || visible.height <= 0.0) return std::nullopt;
    return visible;
}

struct ScrollDelta {
    int dx{}, dy{};
    bool zero() const { return dx == 0 && dy == 0; }
    bool operator==(const ScrollDelta&) const = default;
};

inline int revealAxis(double boxStart, double boxSize, double clipStart, double clipSize) {
    if (boxSize >= clipSize)
        return static_cast<int>(std::llround(boxStart - clipStart));
    if (boxStart < clipStart)
        return static_cast<int>(std::llround(boxStart - clipStart));
    const double boxEnd = boxStart + boxSize;
    const double clipEnd = clipStart + clipSize;
    if (boxEnd > clipEnd)
        return static_cast<int>(std::llround(boxEnd - clipEnd));
    return 0;
}

// Signed scroll needed on the pane owning `clip` so `inner` (in the same coordinates) lies
// inside the clip. Positive scroll moves content left/up. Zero when already fully visible.
inline ScrollDelta scrollToReveal(const Box& inner, const Box& clip) {
    if (inner.width <= 0.0 || inner.height <= 0.0 || clip.width <= 0.0 || clip.height <= 0.0)
        return {0, 0};
    return {revealAxis(inner.x, inner.width, clip.x, clip.width),
            revealAxis(inner.y, inner.height, clip.y, clip.height)};
}

// One observed live pane instance, as reported after a layout change or parent movement.
// Display `name` is never identity: two identically named lists differ in slot/pane.
struct PaneInstance {
    Id pane{};
    Id slot{};
    Id document{};
    std::wstring name;
    std::wstring context;
    Point scrollAnchor{};
    LocalTransform transform{};
    Box viewport{};
    Box clip{};
    bool operator==(const PaneInstance&) const = default;
};

enum class ReacquireStatus { Resolved, Missing, Ambiguous };
struct ReacquireResult {
    ReacquireStatus status{ReacquireStatus::Missing};
    std::optional<PaneInstance> instance;
    std::size_t matches{};
    std::wstring message;
};

// Resolves a recreated child among observed instances using stable slot + document identity +
// local context. Display names are ignored. Zero candidates stays Missing; more than one
// matching candidate is Ambiguous and never guessed.
inline ReacquireResult resolveRecreatedPane(const NestedPaneLevel& expected,
                                             const std::vector<PaneInstance>& candidates) {
    ReacquireResult result;
    std::vector<PaneInstance> matches;
    for (const PaneInstance& candidate : candidates) {
        if (candidate.pane == 0) continue;
        if (candidate.slot == 0 || candidate.slot != expected.slot) continue;
        if (candidate.document != expected.document) continue;
        if (candidate.context != expected.context) continue;
        matches.push_back(candidate);
    }
    result.matches = matches.size();
    if (matches.empty()) {
        result.status = ReacquireStatus::Missing;
        result.message = L"no live child matches slot, document and local context";
    } else if (matches.size() > 1) {
        result.status = ReacquireStatus::Ambiguous;
        result.message = L"multiple children match identity and local context; pause";
    } else {
        result.status = ReacquireStatus::Resolved;
        result.instance = matches.front();
        result.message = L"child instance reacquired by identity and local context";
    }
    return result;
}

inline NestedPaneLevel levelFromInstance(const PaneInstance& instance) {
    NestedPaneLevel level;
    level.pane = instance.pane;
    level.slot = instance.slot;
    level.document = instance.document;
    level.context = instance.context;
    level.scrollAnchor = instance.scrollAnchor;
    level.transform = instance.transform;
    level.viewport = instance.viewport;
    level.clip = instance.clip;
    return level;
}

// Applies the reacquired instance's live geometry and handle while retaining the stable
// identity fields (slot/document/context). A recreated child's scroll position comes from the
// new instance rather than the destroyed handle.
inline void applyReacquiredInstance(NestedPaneLevel& level, const PaneInstance& instance) {
    level.pane = instance.pane;
    level.scrollAnchor = instance.scrollAnchor;
    level.transform = instance.transform;
    level.viewport = instance.viewport;
    level.clip = instance.clip;
}

enum class NestedStage { ExposeChild, AwaitReacquire, RevealInner, Paused, Done };
enum class NestedPauseReason {
    None,
    InvalidTarget,
    MissingChild,
    AmbiguousChild,
    ChildNotExposed,
    ResultHiddenByClip,
};
enum class NestedActionKind { MoveChildIntoView, ReacquireChild, RevealInnerRow, Paused, Done };

struct NestedAction {
    NestedActionKind kind{NestedActionKind::Done};
    int level{-1};        // pane level receiving a movement, or child level to reacquire
    Id pane{};            // current valid pane instance handle (never a stale child)
    int dx{}, dy{};
    NestedPauseReason pauseReason{NestedPauseReason::None};
    std::wstring message;
};

// Deterministic nested reveal controller. Each next() either moves the current parent pane to
// expose its child, asks to reacquire that child, moves the innermost pane to reveal the row,
// or pauses. Once paused it never emits another movement. Movement actions always carry the
// live pane instance currently stored for that level.
class NestedRevealController {
    NestedTarget target_;
    Box resultLocal_;
    int exposeLevel_{};
    NestedStage stage_{NestedStage::Done};
    NestedPauseReason pauseReason_{NestedPauseReason::None};
    std::wstring message_;
    bool started_{};

    void pause(NestedPauseReason reason, std::wstring message) {
        stage_ = NestedStage::Paused;
        pauseReason_ = reason;
        message_ = std::move(message);
    }
    NestedAction pausedAction() const {
        NestedAction action;
        action.kind = NestedActionKind::Paused;
        action.pauseReason = pauseReason_;
        action.message = message_;
        return action;
    }
    NestedAction doneAction() const {
        NestedAction action;
        action.kind = NestedActionKind::Done;
        action.message = message_;
        return action;
    }
    NestedAction reacquireAction() const {
        const int childLevel = exposeLevel_ + 1;
        NestedAction action;
        action.kind = NestedActionKind::ReacquireChild;
        action.level = childLevel;
        action.pane = target_.levels[static_cast<std::size_t>(childLevel)].pane;
        action.message = message_;
        return action;
    }
    NestedAction planExposeChild() {
        const int childLevel = exposeLevel_ + 1;
        const NestedPaneLevel& parent = target_.levels[static_cast<std::size_t>(exposeLevel_)];
        if (parent.pane == 0) {
            pause(NestedPauseReason::InvalidTarget, L"parent pane handle is not valid");
            return pausedAction();
        }
        const Box& childViewport = target_.levels[static_cast<std::size_t>(childLevel)].viewport;
        const ScrollDelta delta = scrollToReveal(childViewport, parent.clip);
        if (!delta.zero()) {
            nestedScrollPane(target_, exposeLevel_, delta.dx, delta.dy);
            stage_ = NestedStage::AwaitReacquire;
            message_ = L"moved parent pane to expose child; reacquire child after layout change";
            NestedAction action;
            action.kind = NestedActionKind::MoveChildIntoView;
            action.level = exposeLevel_;
            action.pane = parent.pane;
            action.dx = delta.dx;
            action.dy = delta.dy;
            action.message = message_;
            return action;
        }
        const Box overlap = intersectBox(childViewport, parent.clip);
        if (overlap.width <= 0.0 || overlap.height <= 0.0) {
            pause(NestedPauseReason::ChildNotExposed,
                  L"child viewport does not intersect the parent clip");
            return pausedAction();
        }
        // Entering the child always validates/reacquires its instance first.
        stage_ = NestedStage::AwaitReacquire;
        message_ = L"child exposed; reacquire child identity before descending";
        return reacquireAction();
    }
    NestedAction planRevealInner() {
        const int innerLevel = static_cast<int>(target_.levels.size()) - 1;
        const NestedPaneLevel& inner = target_.levels[static_cast<std::size_t>(innerLevel)];
        if (inner.pane == 0) {
            pause(NestedPauseReason::InvalidTarget, L"inner pane handle is not valid");
            return pausedAction();
        }
        const ScrollDelta delta = scrollToReveal(resultLocal_, inner.clip);
        if (!delta.zero()) {
            nestedScrollPane(target_, innerLevel, delta.dx, delta.dy);
            resultLocal_.x -= delta.dx;
            resultLocal_.y -= delta.dy;
            NestedAction action;
            action.kind = NestedActionKind::RevealInnerRow;
            action.level = innerLevel;
            action.pane = inner.pane;
            action.dx = delta.dx;
            action.dy = delta.dy;
            action.message = L"moved inner pane to reveal the row";
            if (!visibleNestedBox(target_, resultLocal_)) {
                pause(NestedPauseReason::ResultHiddenByClip,
                      L"result remains hidden by an ancestor clip after inner movement");
                return pausedAction();
            }
            message_ = action.message;
            return action;
        }
        if (!visibleNestedBox(target_, resultLocal_)) {
            pause(NestedPauseReason::ResultHiddenByClip,
                  L"result is hidden by an ancestor clip");
            return pausedAction();
        }
        stage_ = NestedStage::Done;
        message_ = L"nested result revealed inside all ancestor clips";
        return doneAction();
    }
public:
    void start(const NestedTarget& target, const Box& resultLocal) {
        target_ = target;
        resultLocal_ = resultLocal;
        pauseReason_ = NestedPauseReason::None;
        message_.clear();
        started_ = true;
        if (!target_.valid()) {
            pause(NestedPauseReason::InvalidTarget, L"nested target chain is invalid");
            return;
        }
        if (target_.levels.size() == 1) {
            stage_ = NestedStage::RevealInner;
        } else {
            exposeLevel_ = 0;
            stage_ = NestedStage::ExposeChild;
        }
    }

    // Plans and applies the next step. Movement actions mutate the controller's target copy
    // (scroll an updated level) so the next call observes the result.
    NestedAction next() {
        if (!started_) return doneAction();
        switch (stage_) {
        case NestedStage::ExposeChild: return planExposeChild();
        case NestedStage::AwaitReacquire: return reacquireAction();
        case NestedStage::RevealInner: return planRevealInner();
        case NestedStage::Paused: return pausedAction();
        case NestedStage::Done: return doneAction();
        }
        return doneAction();
    }

    // Reports the live child candidates after a parent movement or layout change. Resolves the
    // child by identity + local context; ambiguity or absence pauses with no further movement.
    ReacquireResult resolveChild(const std::vector<PaneInstance>& candidates) {
        ReacquireResult result;
        if (stage_ != NestedStage::AwaitReacquire) {
            result.status = ReacquireStatus::Missing;
            result.message = L"controller is not awaiting child reacquisition";
            return result;
        }
        const int childLevel = exposeLevel_ + 1;
        if (childLevel >= static_cast<int>(target_.levels.size())) {
            pause(NestedPauseReason::MissingChild, L"child level no longer exists");
            result.message = message_;
            return result;
        }
        NestedPaneLevel& child = target_.levels[static_cast<std::size_t>(childLevel)];
        result = resolveRecreatedPane(child, candidates);
        if (result.status == ReacquireStatus::Resolved) {
            applyReacquiredInstance(child, *result.instance);
            if (childLevel >= static_cast<int>(target_.levels.size()) - 1) {
                stage_ = NestedStage::RevealInner;
                message_ = L"child reacquired; ready to reveal the inner row";
            } else {
                exposeLevel_ = childLevel;
                stage_ = NestedStage::ExposeChild;
                message_ = L"child reacquired; expose the next nested child";
            }
        } else if (result.status == ReacquireStatus::Ambiguous) {
            pause(NestedPauseReason::AmbiguousChild, result.message);
        } else {
            pause(NestedPauseReason::MissingChild, result.message);
        }
        return result;
    }

    NestedStage stage() const { return stage_; }
    bool paused() const { return stage_ == NestedStage::Paused; }
    bool done() const { return stage_ == NestedStage::Done; }
    NestedPauseReason pauseReason() const { return pauseReason_; }
    const std::wstring& message() const { return message_; }
    const NestedTarget& target() const { return target_; }
    Box resultLocal() const { return resultLocal_; }
};

// A result report tagged with the exact parent-to-innermost pane-instance chain that produced
// it. Only reports whose full chain equals the selected target's live chain are supplied;
// identically named sibling lists therefore cannot contribute hits.
struct NestedPanelResult {
    std::vector<Id> paneChain;
    std::wstring text;
    Box localBox{};
    bool operator==(const NestedPanelResult&) const = default;
};

inline std::vector<NestedPanelResult> resultsFromSelectedChain(
    const std::vector<NestedPanelResult>& all, const NestedTarget& selected) {
    const std::vector<Id> chain = selected.paneIds().levels;
    std::vector<NestedPanelResult> result;
    if (chain.empty()) return result;
    for (const NestedPanelResult& candidate : all)
        if (candidate.paneChain == chain) result.push_back(candidate);
    return result;
}

}  // namespace vf
