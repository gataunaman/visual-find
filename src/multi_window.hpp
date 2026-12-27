#pragma once
// Pure deterministic models for searching multiple open windows (PLANS.md feature 34).
// Each selected target owns one independent document session (revision, query progress,
// selected hit). One immutable query is fanned out to every active target's index. Results are
// grouped by window/pane. Foreground-dependent scans are queued one at a time; minimized or
// covered windows without accessible text stay pending until a usable view exists. Selection
// revalidates the live target instance and document identity before switching; activation
// failure leaves the result pending. Worker completions carry full identity + run token so a
// stale worker from one window can never publish geometry into another.
#include "document.hpp"
#include "session.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

enum class SessionProgress { Pending, Scanning, Complete, Closed };

// Current live observation of one top-level window. Display `title` is never identity; two
// windows with identical titles are distinguished by TargetId + live instance generation.
struct WindowView {
    TargetId target{};
    Id instance{};        // live target instance/generation; changes when recreated
    Id pane{};
    Id document{};
    std::wstring title;   // display only
    bool exists{true};
    bool minimized{false};
    bool covered{false};
    bool accessibleText{false};
    bool foregroundAvailable{true};
    bool canActivate{true};
    bool operator==(const WindowView&) const = default;
};

struct ScanJob {
    Id sessionId{};
    std::uint64_t runToken{};
    TargetId target{};
    Id instance{};
    Id pane{};
    Id document{};
    bool accessibleText{};
    std::wstring title;
};

// Worker completion. Every field is validated against the session and live window before any
// blocks/geometry are published.
struct ScanCompletion {
    Id sessionId{};
    std::uint64_t runToken{};
    TargetId target{};
    Id instance{};
    Id pane{};
    Id document{};
    std::vector<Block> blocks;
    std::vector<Box> regions;  // geometry to publish for this target only
};

enum class ScanPublishStatus {
    Published,
    SessionClosed,
    NoActiveRun,
    StaleRun,
    WrongTarget,
    WrongDocument,
};

enum class SelectStatus {
    Selected,
    ActivationFailed,
    TargetChanged,
    DocumentChanged,
    StaleResult,
};

struct SelectResult {
    SelectStatus status{SelectStatus::StaleResult};
    Id sessionId{};
    TargetId target{};
    Id pane{};
    Id document{};
    Hit hit{};
    bool switched{};
    bool pending{};
    std::wstring message;
};

struct WindowResult {
    Id sessionId{};
    Id revision{};
    Id queryId{};
    TargetId target{};
    Id pane{};
    Id document{};
    Hit hit{};
    std::wstring text;
    bool selected{};
};

struct ResultGroup {
    TargetId target{};
    Id pane{};
    Id document{};
    Id sessionId{};
    Id revision{};
    Id queryId{};
    std::wstring title;
    std::vector<WindowResult> results;
};

struct SessionSnapshot {
    Id sessionId{};
    TargetId target{};
    Id instance{};
    Id pane{};
    Id document{};
    std::wstring title;
    std::uint64_t revision{};
    std::uint64_t queryRevision{};
    std::uint64_t indexRevision{};
    Id queryId{};
    std::wstring query;
    SessionProgress progress{SessionProgress::Pending};
    bool closed{};
    bool scanned{};
    std::size_t hitCount{};
    std::size_t blockCount{};
    std::optional<Hit> selected;
    std::vector<Box> geometry;
};

struct QueryBroadcast {
    Id queryId{};
    std::wstring text;
    std::size_t sessionCount{};
    std::vector<Id> sessionIds;
};

class MultiWindowSearch {
    struct Session {
        Id id{};
        TargetId target{};
        Id instance{};
        Id pane{};
        Id document{};
        std::wstring title;
        std::uint64_t revision{};
        std::uint64_t queryRevision{};
        std::uint64_t indexRevision{};
        Id queryId{};
        std::wstring query;
        std::vector<Block> blocks;
        std::vector<Hit> hits;
        std::optional<Hit> selected;
        std::vector<Box> geometry;
        SessionProgress progress{SessionProgress::Pending};
        std::uint64_t activeRun{};
        bool scanned{};
        bool closed{};
    };
    struct PendingSelection {
        Id sessionId{};
        Hit hit{};
        std::uint64_t sessionRevision{};
        TargetId target{};
        Id instance{};
        Id document{};
        Id pane{};
    };

    std::vector<WindowView> live_;
    std::vector<Session> sessions_;
    Id nextSessionId_{1};
    Id nextQueryId_{1};
    std::uint64_t nextRunToken_{1};
    Id activeSessionId_{};
    Id currentQueryId_{};
    std::wstring currentQuery_;
    std::optional<PendingSelection> pending_;

    WindowView* findLive(TargetId target) {
        for (auto& view : live_) if (view.target == target) return &view;
        return nullptr;
    }
    const WindowView* findLive(TargetId target) const {
        for (const auto& view : live_) if (view.target == target) return &view;
        return nullptr;
    }
    Session* findSession(Id sessionId) {
        for (auto& session : sessions_) if (session.id == sessionId) return &session;
        return nullptr;
    }
    const Session* findSession(Id sessionId) const {
        for (const auto& session : sessions_) if (session.id == sessionId) return &session;
        return nullptr;
    }
    bool runningScan() const {
        for (const auto& session : sessions_)
            if (!session.closed && session.progress == SessionProgress::Scanning)
                return true;
        return false;
    }
    static std::wstring hitText(const Session& session, const Hit& hit) {
        for (const Block& block : session.blocks) {
            if (block.id != hit.block) continue;
            const std::wstring text = sourceText(block, hit.begin, hit.end);
            if (!text.empty()) return text;
            return block.original;
        }
        return {};
    }
    static bool containsHit(const std::vector<Hit>& hits, const Hit& hit) {
        return std::find(hits.begin(), hits.end(), hit) != hits.end();
    }
    void refreshHits(Session& session) {
        session.hits.clear();
        if (!session.query.empty()) {
            DocumentIndex index(session.blocks);
            session.hits = index.find(session.query);
        }
        if (session.selected && !containsHit(session.hits, *session.selected))
            session.selected.reset();
    }
    void clearPendingFor(Id sessionId) {
        if (pending_ && pending_->sessionId == sessionId) pending_.reset();
    }
    void closeSession(Session& session) {
        if (session.closed) return;
        session.closed = true;
        session.progress = SessionProgress::Closed;
        session.activeRun = 0;
        if (activeSessionId_ == session.id) activeSessionId_ = 0;
        clearPendingFor(session.id);
    }
    void closeSessionsForTarget(TargetId target) {
        for (auto& session : sessions_)
            if (session.target == target) closeSession(session);
        if (pending_ && pending_->target == target) pending_.reset();
    }
    Id createSession(const WindowView& view, const std::vector<Block>& blocks) {
        Session session;
        session.id = nextSessionId_++;
        session.target = view.target;
        session.instance = view.instance;
        session.pane = view.pane;
        session.document = view.document;
        session.title = view.title;
        session.blocks = blocks;
        session.queryId = currentQueryId_;
        session.query = currentQuery_;
        session.queryRevision = currentQueryId_ ? 1 : 0;
        session.indexRevision = 1;
        session.revision = 1;
        session.progress = SessionProgress::Pending;
        refreshHits(session);
        sessions_.push_back(std::move(session));
        return sessions_.back().id;
    }
    void closeIfIncompatible(const WindowView& view) {
        if (!view.exists) {
            closeSessionsForTarget(view.target);
            return;
        }
        for (auto& session : sessions_) {
            if (session.closed || session.target != view.target) continue;
            if (session.instance != view.instance || session.pane != view.pane ||
                session.document != view.document)
                closeSession(session);
        }
    }

    SelectResult attemptSelect(Id sessionId, const Hit& hit, bool retry,
                               const PendingSelection* expected) {
        SelectResult result;
        result.sessionId = sessionId;
        result.hit = hit;
        Session* session = findSession(sessionId);
        if (!session) {
            result.status = SelectStatus::StaleResult;
            result.message = L"session no longer exists";
            return result;
        }
        result.target = session->target;
        result.pane = session->pane;
        result.document = session->document;
        const WindowView* live = findLive(session->target);
        if (session->closed) {
            if (!live || !live->exists) {
                result.status = SelectStatus::TargetChanged;
                result.message = L"target window closed; old result cannot navigate";
            } else if (live->document != session->document) {
                result.status = SelectStatus::DocumentChanged;
                result.message = L"document replaced; old result cannot navigate replacement";
            } else if (live->instance != session->instance || live->pane != session->pane) {
                result.status = SelectStatus::TargetChanged;
                result.message = L"target instance replaced; old result cannot navigate";
            } else {
                result.status = SelectStatus::StaleResult;
                result.message = L"session closed; old result cannot navigate";
            }
            return result;
        }
        if (retry && expected) {
            if (session->revision != expected->sessionRevision ||
                session->document != expected->document ||
                session->instance != expected->instance) {
                result.status = SelectStatus::StaleResult;
                result.message = L"result changed while pending; pending result retired";
                return result;
            }
        }
        if (!live || !live->exists) {
            result.status = SelectStatus::TargetChanged;
            result.message = L"target window no longer exists";
            return result;
        }
        if (live->instance != session->instance || live->pane != session->pane) {
            result.status = SelectStatus::TargetChanged;
            result.message = L"target instance or pane identity changed before switching";
            return result;
        }
        if (live->document != session->document) {
            result.status = SelectStatus::DocumentChanged;
            result.message = L"document identity changed; old result rejected";
            return result;
        }
        if (!containsHit(session->hits, hit)) {
            result.status = SelectStatus::StaleResult;
            result.message = L"hit is not in the current session revision";
            return result;
        }
        const bool canActivate = live->canActivate && live->foregroundAvailable &&
                                 !live->minimized;
        if (!canActivate) {
            result.status = SelectStatus::ActivationFailed;
            result.pending = true;
            result.message = L"activation failed; result left pending and selection unchanged";
            pending_ = PendingSelection{session->id, hit, session->revision, session->target,
                                        session->instance, session->document, session->pane};
            return result;
        }
        result.switched = activeSessionId_ != session->id;
        activeSessionId_ = session->id;
        session->selected = hit;
        ++session->revision;
        pending_.reset();
        result.status = SelectStatus::Selected;
        result.message = L"target instance and document revalidated; selection switched";
        return result;
    }
public:
    // Registers/updates the live observation of a window. Closing a window or changing its
    // instance/pane/document retires sessions for that old identity. An unrelated window's
    // sessions are untouched.
    void observeWindow(const WindowView& view) {
        WindowView* existing = findLive(view.target);
        if (!existing) live_.push_back(view);
        else *existing = view;
        closeIfIncompatible(view);
    }

    void closeWindow(TargetId target) {
        for (auto& view : live_) {
            if (view.target != target) continue;
            view.exists = false;
            break;
        }
        closeSessionsForTarget(target);
    }

    // Opens (or reuses) the one document session for this selected target. Returns 0 when the
    // view lacks a valid target, instance, pane, or document identity.
    Id openSession(const WindowView& view, const std::vector<Block>& blocks = {}) {
        if (!view.exists || view.target.process == 0 || view.target.window == 0 ||
            view.instance == 0 || view.pane == 0 || view.document == 0)
            return 0;
        WindowView* existing = findLive(view.target);
        if (!existing) live_.push_back(view);
        else *existing = view;
        for (auto& session : sessions_) {
            if (session.closed || session.target != view.target || session.pane != view.pane)
                continue;
            if (session.instance == view.instance && session.document == view.document)
                return session.id;
            closeSession(session);
        }
        return createSession(view, blocks);
    }

    // Replaces the document in `target`: retires every old-document session/result for that
    // window and opens one fresh session with a new identity, queried by the current query.
    Id replaceDocument(TargetId target, Id newDocument, const std::vector<Block>& blocks = {}) {
        WindowView* live = findLive(target);
        if (!live || !live->exists || newDocument == 0) return 0;
        if (live->document == newDocument) {
            for (const auto& session : sessions_)
                if (!session.closed && session.target == target &&
                    session.document == newDocument && session.pane == live->pane)
                    return session.id;
            return createSession(*live, blocks);
        }
        live->document = newDocument;
        closeSessionsForTarget(target);
        return createSession(*live, blocks);
    }

    // Fans the same immutable query out to every active per-target index. Every active
    // session bumps only its own query/revision counters; closed sessions are untouched.
    QueryBroadcast setQuery(const std::wstring& text) {
        ++nextQueryId_;
        currentQueryId_ = nextQueryId_;
        currentQuery_ = text;
        QueryBroadcast broadcast;
        broadcast.queryId = currentQueryId_;
        broadcast.text = text;
        for (auto& session : sessions_) {
            if (session.closed) continue;
            session.query = text;
            session.queryId = currentQueryId_;
            ++session.queryRevision;
            ++session.revision;
            refreshHits(session);
            broadcast.sessionIds.push_back(session.id);
        }
        broadcast.sessionCount = broadcast.sessionIds.size();
        return broadcast;
    }

    // Dispatches at most one foreground-dependent scan at a time. A minimized or covered
    // window without accessible text stays pending. Accessible text needs no usable view.
    std::optional<ScanJob> beginNextScan() {
        if (runningScan()) return std::nullopt;
        for (auto& session : sessions_) {
            if (session.closed || session.progress != SessionProgress::Pending) continue;
            const WindowView* view = findLive(session.target);
            if (!view || !view->exists) continue;
            if (view->instance != session.instance || view->pane != session.pane ||
                view->document != session.document)
                continue;
            const bool usableView = !view->minimized && !view->covered;
            const bool canRun = view->accessibleText ||
                                (usableView && view->foregroundAvailable && view->canActivate);
            if (!canRun) continue;
            session.progress = SessionProgress::Scanning;
            session.activeRun = ++nextRunToken_;
            ScanJob job;
            job.sessionId = session.id;
            job.runToken = session.activeRun;
            job.target = session.target;
            job.instance = session.instance;
            job.pane = session.pane;
            job.document = session.document;
            job.accessibleText = view->accessibleText;
            job.title = session.title;
            return job;
        }
        return std::nullopt;
    }

    // Publishes a worker completion only when session, run token, target instance, pane and
    // document all match. Stale workers never mutate another session's blocks or geometry.
    ScanPublishStatus finishScan(const ScanCompletion& completion) {
        Session* session = findSession(completion.sessionId);
        if (!session) return ScanPublishStatus::StaleRun;
        if (session->closed) return ScanPublishStatus::SessionClosed;
        if (session->progress != SessionProgress::Scanning || session->activeRun == 0)
            return ScanPublishStatus::NoActiveRun;
        if (completion.runToken != session->activeRun) return ScanPublishStatus::StaleRun;
        const WindowView* view = findLive(session->target);
        if (completion.target != session->target || completion.instance != session->instance ||
            completion.pane != session->pane || !view || !view->exists ||
            view->instance != session->instance || view->pane != session->pane)
            return ScanPublishStatus::WrongTarget;
        if (completion.document != session->document || view->document != session->document)
            return ScanPublishStatus::WrongDocument;
        session->blocks = completion.blocks;
        session->geometry = completion.regions;
        ++session->indexRevision;
        ++session->revision;
        session->scanned = true;
        refreshHits(*session);
        session->progress = SessionProgress::Complete;
        session->activeRun = 0;
        return ScanPublishStatus::Published;
    }

    // Revalidates the target instance and document identity before switching selection.
    // Activation failure leaves the result pending without changing the selected hit.
    SelectResult selectResult(Id sessionId, const Hit& hit) {
        pending_.reset();
        return attemptSelect(sessionId, hit, false, nullptr);
    }

    // Retries the pending selection after the window becomes activatable. Identity is checked
    // again; if the window closed or its document/target changed the old result is retired.
    std::optional<SelectResult> retryPendingSelection() {
        if (!pending_) return std::nullopt;
        const PendingSelection expected = *pending_;
        SelectResult result = attemptSelect(expected.sessionId, expected.hit, true, &expected);
        if (result.status != SelectStatus::ActivationFailed) pending_.reset();
        return result;
    }

    bool hasPendingSelection() const { return pending_.has_value(); }
    std::optional<Hit> pendingHit() const {
        return pending_ ? std::optional<Hit>(pending_->hit) : std::nullopt;
    }
    Id activeSession() const { return activeSessionId_; }

    std::vector<ResultGroup> groupedResults() const {
        std::vector<ResultGroup> groups;
        for (const auto& session : sessions_) {
            if (session.closed || session.hits.empty()) continue;
            ResultGroup group;
            group.target = session.target;
            group.pane = session.pane;
            group.document = session.document;
            group.sessionId = session.id;
            group.revision = session.revision;
            group.queryId = session.queryId;
            group.title = session.title;
            for (const Hit& hit : session.hits) {
                WindowResult result;
                result.sessionId = session.id;
                result.revision = session.revision;
                result.queryId = session.queryId;
                result.target = session.target;
                result.pane = session.pane;
                result.document = session.document;
                result.hit = hit;
                result.text = hitText(session, hit);
                result.selected = session.selected && *session.selected == hit;
                group.results.push_back(std::move(result));
            }
            if (!group.results.empty()) groups.push_back(std::move(group));
        }
        return groups;
    }

    std::vector<SessionSnapshot> sessions() const {
        std::vector<SessionSnapshot> result;
        result.reserve(sessions_.size());
        for (const auto& session : sessions_) {
            SessionSnapshot snapshot;
            snapshot.sessionId = session.id;
            snapshot.target = session.target;
            snapshot.instance = session.instance;
            snapshot.pane = session.pane;
            snapshot.document = session.document;
            snapshot.title = session.title;
            snapshot.revision = session.revision;
            snapshot.queryRevision = session.queryRevision;
            snapshot.indexRevision = session.indexRevision;
            snapshot.queryId = session.queryId;
            snapshot.query = session.query;
            snapshot.progress = session.progress;
            snapshot.closed = session.closed;
            snapshot.scanned = session.scanned;
            snapshot.hitCount = session.hits.size();
            snapshot.blockCount = session.blocks.size();
            snapshot.selected = session.selected;
            snapshot.geometry = session.geometry;
            result.push_back(std::move(snapshot));
        }
        return result;
    }

    std::optional<SessionSnapshot> session(Id sessionId) const {
        const Session* session = findSession(sessionId);
        if (!session) return std::nullopt;
        for (const auto& snapshot : sessions())
            if (snapshot.sessionId == sessionId) return snapshot;
        return std::nullopt;
    }
};

}  // namespace vf
