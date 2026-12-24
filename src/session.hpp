#pragma once
#include <cstdint>
#include <string>
#include <utility>

namespace vf {

// Identity of the window a session reads. A reused handle in another process (or a replaced
// window in the same process) is not the same target.
struct TargetId {
    std::uint64_t process{};
    std::uint64_t window{};
    bool valid() const { return window != 0; }
    bool operator==(const TargetId&) const = default;
};

// Revision of one piece of work. Keep all four counters: a single invalidation token would
// either discard useful extraction on a keystroke or let stale navigation win a race.
struct SessionRevision {
    std::uint64_t session{};
    std::uint64_t layout{};
    std::uint64_t frame{};
    std::uint64_t query{};
    bool operator==(const SessionRevision&) const = default;
};

enum class SessionPhase { Closed, Running, Paused };
enum class FocusOwner { None, SearchBar, Target, Other };

struct FocusChange {
    bool paused{};   // target highlights must be hidden
    bool resumed{};  // fresh geometry check is required
};

// Pure lifetime and cancellation state for one search session. No Win32 handles or OCR types live
// here, so late worker messages and focus transitions can be tested without a desktop.
class SessionState {
    SessionPhase phase_{SessionPhase::Closed};
    FocusOwner focus_{FocusOwner::None};
    TargetId target_{};
    std::wstring query_;
    std::uint64_t session_{}, layout_{}, frame_{}, queryRevision_{};
    std::uint64_t navigation_{};
    bool navigationValid_{};

    SessionRevision snapshot() const {
        return {session_, layout_, frame_, queryRevision_};
    }
public:
    bool active() const { return phase_ != SessionPhase::Closed; }
    SessionPhase phase() const { return phase_; }
    FocusOwner focus() const { return focus_; }
    const TargetId& target() const { return target_; }
    const std::wstring& query() const { return query_; }
    SessionRevision revision() const { return snapshot(); }

    // Opens a fresh session for `target`: new revision, empty query, search bar focused.
    void open(TargetId target) {
        target_ = target;
        ++session_;
        ++layout_;
        ++queryRevision_;
        query_.clear();
        phase_ = SessionPhase::Running;
        focus_ = FocusOwner::SearchBar;
        cancelNavigation();
    }

    // Ends the session. Every message carrying an earlier revision becomes stale.
    void close() {
        ++session_;
        ++layout_;
        ++queryRevision_;
        cancelNavigation();
        query_.clear();
        target_ = {};
        phase_ = SessionPhase::Closed;
        focus_ = FocusOwner::None;
    }

    // A new pixel sample was requested. Keeps the target and query; invalidates older frames and
    // pending movement. Returns the revision the worker must attach to its results.
    SessionRevision refresh() {
        if (phase_ == SessionPhase::Closed) return {};
        ++frame_;
        cancelNavigation();
        return snapshot();
    }

    // Incompatible resize, zoom/reflow or pane layout replacement: invalidates visual anchors and
    // pending movement while keeping the target, frame and query text.
    bool relayout() {
        if (phase_ == SessionPhase::Closed) return false;
        ++layout_;
        cancelNavigation();
        return true;
    }

    // The query text changed. Same text is a no-op, so a rebuild does not invalidate itself.
    SessionRevision editQuery(std::wstring text) {
        if (phase_ == SessionPhase::Closed) return {};
        if (text == query_) return snapshot();
        query_ = std::move(text);
        ++queryRevision_;
        cancelNavigation();
        return snapshot();
    }

    // The target changed or was replaced while the session stayed open. Its old work is discarded,
    // but the query text stays available for the new target.
    void changeTarget(TargetId target) {
        if (phase_ == SessionPhase::Closed || target == target_) return;
        target_ = target;
        ++session_;
        ++layout_;
        ++queryRevision_;
        cancelNavigation();
        phase_ = target.valid() ? SessionPhase::Running : SessionPhase::Paused;
    }

    // Focus moved between the search bar, the target and an unrelated application. A click on the
    // target keeps the session and overlay; an unrelated window pauses/hides it; returning asks
    // for a fresh geometry check.
    FocusChange focus(FocusOwner owner) {
        FocusChange change;
        if (phase_ == SessionPhase::Closed || owner == focus_ || owner == FocusOwner::None) return change;
        switch (owner) {
        case FocusOwner::SearchBar:
        case FocusOwner::Target:
            if (phase_ == SessionPhase::Paused) {
                phase_ = SessionPhase::Running;
                ++layout_;
                cancelNavigation();
                change.resumed = true;
            }
            focus_ = owner;
            break;
        case FocusOwner::Other:
            phase_ = SessionPhase::Paused;
            focus_ = owner;
            cancelNavigation();
            change.paused = true;
            break;
        case FocusOwner::None:
            break;
        }
        return change;
    }

    // Navigation requests are monotonic. Manual interference or any stale-producing transition
    // invalidates the current one before another movement may be scheduled.
    std::uint64_t requestNavigation() {
        if (phase_ != SessionPhase::Running) return 0;
        navigationValid_ = true;
        return ++navigation_;
    }
    bool navigationCurrent(std::uint64_t id) const {
        return phase_ == SessionPhase::Running && navigationValid_ && id != 0 && id == navigation_;
    }
    void cancelNavigation() { navigationValid_ = false; }

    // Workers attach the revision they started under. Results from a closed, paused, replaced or
    // refreshed frame must be ignored; query results additionally require the same query revision.
    bool acceptsSession(std::uint64_t session) const {
        return phase_ == SessionPhase::Running && session == session_;
    }
    bool acceptsFrame(const SessionRevision& origin) const {
        return phase_ == SessionPhase::Running && origin.session == session_ &&
               origin.layout == layout_ && origin.frame == frame_;
    }
    bool acceptsQuery(const SessionRevision& origin) const {
        return acceptsFrame(origin) && origin.query == queryRevision_;
    }

    // Current revision for a worker that starts now.
    SessionRevision current() const { return snapshot(); }
};

}  // namespace vf
