#pragma once
// Pure deterministic model for searching previously seen screens (PLANS.md P4, feature 37).
// A sequence of stable observations is collapsed into chronological intervals with
// first-seen/last-seen timestamps while meaningful text edits create new intervals and
// distinct content versions. History results open their recorded context; a live target is
// only offered through a separate lookup when it is still available.
#include "document.hpp"
#include "search.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// Extra recorded context attached to an observation (window title, viewport, scroll state).
struct ScreenContext {
    std::wstring appLabel;
    std::wstring windowTitle;
    std::wstring targetId;
    Box viewport{};
    std::int64_t scrollX{}, scrollY{};
    Id capturedRevision{};
    std::uint64_t capturedAt{};
};

struct ScreenObservation {
    std::uint64_t timestamp{};  // monotonic milliseconds
    std::wstring appLabel;
    Id sourceRevision{};
    std::vector<std::wstring> lines;
    ScreenContext context{};
};

struct ContentVersion {
    Id version{};
    std::wstring appLabel;
    std::vector<std::wstring> lines;  // spelling of the first observation of this version
    std::uint64_t firstSeen{}, lastSeen{};
    std::size_t observationCount{};
};

struct HistoryInterval {
    Id interval{};
    Id version{};
    std::wstring appLabel;
    Id sourceRevision{};
    std::uint64_t firstSeen{}, lastSeen{};
    std::size_t observationCount{};
    ScreenContext context{};  // recorded at the interval's first observation
};

enum class ObserveOutcome {
    IgnoredUnstable,
    IgnoredOutOfOrder,
    Extended,                // unchanged neighbor collapsed into the open interval
    NewIntervalSameVersion,  // content returned to an earlier version
    NewIntervalNewVersion,   // meaningful edit created a new content version
};

// Live target snapshot used for the separate live lookup offer. Never stored in history.
struct LiveTarget {
    std::wstring targetId;
    std::wstring appLabel;
    std::wstring windowTitle;
    std::vector<std::wstring> lines;
    Id revision{};
    bool available{true};
};

struct LiveOffer {
    bool available{};
    std::wstring targetId;
    std::wstring appLabel;
    std::wstring windowTitle;
};

struct HistorySearchResult {
    std::wstring query;
    Id interval{}, version{};
    std::uint64_t firstSeen{}, lastSeen{};
    std::uint64_t timestamp{};  // when the matched observation was first recorded
    std::wstring appLabel;
    Id sourceRevision{};
    std::wstring matchedLine;
    std::wstring excerpt;
    ScreenContext recordedContext;
    LiveOffer live;  // separate offer; never mixed into the archived result
};

// Archived snapshot opened from a history result. It is read-only and never navigates.
struct RecordedScreen {
    bool archived{true};
    bool liveNavigation{false};
    Id interval{}, version{};
    std::wstring appLabel;
    Id sourceRevision{};
    std::uint64_t firstSeen{}, lastSeen{};
    ScreenContext context;
    std::vector<std::wstring> lines;
};

struct LiveOpen {
    bool liveNavigation{true};
    std::wstring targetId;
    std::wstring appLabel;
    std::wstring windowTitle;
    Id revision{};
    std::vector<std::wstring> lines;
    bool phraseStillPresent{};
    std::wstring matchedLine;
};

class ScreenHistory {
    std::vector<ContentVersion> versions_;
    std::vector<HistoryInterval> intervals_;
    std::map<std::string, Id> versionIndex_;
    Id nextVersionId_{1};
    Id nextIntervalId_{1};
    std::uint64_t lastTimestamp_{};
    bool hasObservation_{};
    std::string normalizedVersionKey(const std::wstring& appLabel,
                                     const std::vector<std::wstring>& lines) const {
        std::string key = escapeWideKey(appLabel);
        key += '\x1f';
        for (const auto& line : lines) {
            key += escapeWideKey(normalize(line));
            key += '\x1e';
        }
        return key;
    }
    static std::string escapeWideKey(const std::wstring& text) {
        // Normalized lines contain no control characters; unit separators delimit safely.
        std::string out;
        out.reserve(text.size() * 2);
        for (wchar_t c : text) {
            const unsigned value = static_cast<unsigned>(c) & 0xFFFFu;
            out.push_back(static_cast<char>(value & 0xFFu));
            out.push_back(static_cast<char>((value >> 8) & 0xFFu));
        }
        return out;
    }
    static std::wstring joinedText(const std::vector<std::wstring>& lines) {
        std::wstring joined;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (i) joined += L'\n';
            joined += lines[i];
        }
        return joined;
    }

public:
    // Records a stable observation. Unstable observations and out-of-order timestamps are
    // ignored. Only normalized text differences (or an application label change) create a new
    // interval; whitespace/case-only changes collapse into the open interval.
    ObserveOutcome observe(const ScreenObservation& observation, bool stable = true) {
        if (!stable) return ObserveOutcome::IgnoredUnstable;
        if (hasObservation_ && observation.timestamp < lastTimestamp_)
            return ObserveOutcome::IgnoredOutOfOrder;
        hasObservation_ = true;
        lastTimestamp_ = observation.timestamp;
        const std::string key = normalizedVersionKey(observation.appLabel, observation.lines);
        ContentVersion* openVersion = nullptr;
        if (!intervals_.empty() && !versions_.empty()) {
            for (auto& version : versions_) {
                if (version.version == intervals_.back().version) {
                    openVersion = &version;
                    break;
                }
            }
        }
        const bool sameAsOpen = openVersion && openVersion->appLabel == observation.appLabel &&
                                normalizedVersionKey(openVersion->appLabel,
                                                     openVersion->lines) == key;
        if (sameAsOpen) {
            HistoryInterval& interval = intervals_.back();
            interval.lastSeen = observation.timestamp;
            ++interval.observationCount;
            interval.sourceRevision = observation.sourceRevision;
            openVersion->lastSeen = observation.timestamp;
            ++openVersion->observationCount;
            return ObserveOutcome::Extended;
        }
        Id versionId = 0;
        bool isNewVersion = false;
        const auto found = versionIndex_.find(key);
        if (found == versionIndex_.end()) {
            ContentVersion version;
            version.version = nextVersionId_++;
            version.appLabel = observation.appLabel;
            version.lines = observation.lines;
            version.firstSeen = observation.timestamp;
            version.lastSeen = observation.timestamp;
            version.observationCount = 1;
            versionId = version.version;
            versions_.push_back(std::move(version));
            versionIndex_.emplace(key, versionId);
            isNewVersion = true;
        } else {
            versionId = found->second;
            for (auto& version : versions_) {
                if (version.version != versionId) continue;
                version.lastSeen = observation.timestamp;
                ++version.observationCount;
                break;
            }
        }
        HistoryInterval interval;
        interval.interval = nextIntervalId_++;
        interval.version = versionId;
        interval.appLabel = observation.appLabel;
        interval.sourceRevision = observation.sourceRevision;
        interval.firstSeen = observation.timestamp;
        interval.lastSeen = observation.timestamp;
        interval.observationCount = 1;
        interval.context = observation.context;
        if (interval.context.appLabel.empty()) interval.context.appLabel = observation.appLabel;
        if (interval.context.capturedAt == 0) interval.context.capturedAt = observation.timestamp;
        if (interval.context.capturedRevision == 0)
            interval.context.capturedRevision = observation.sourceRevision;
        intervals_.push_back(std::move(interval));
        return isNewVersion ? ObserveOutcome::NewIntervalNewVersion
                            : ObserveOutcome::NewIntervalSameVersion;
    }

    std::size_t intervalCount() const { return intervals_.size(); }
    std::size_t versionCount() const { return versions_.size(); }
    const std::vector<HistoryInterval>& intervals() const { return intervals_; }
    const std::vector<ContentVersion>& versions() const { return versions_; }
    const HistoryInterval* interval(Id id) const {
        for (const auto& entry : intervals_) if (entry.interval == id) return &entry;
        return nullptr;
    }
    const ContentVersion* version(Id id) const {
        for (const auto& entry : versions_) if (entry.version == id) return &entry;
        return nullptr;
    }
    std::wstring textForInterval(Id intervalId) const {
        const HistoryInterval* entry = interval(intervalId);
        if (!entry) return {};
        const ContentVersion* content = version(entry->version);
        return content ? joinedText(content->lines) : std::wstring{};
    }

    static std::optional<LiveOffer> offerFor(const ScreenContext& context,
                                             const std::vector<LiveTarget>& liveTargets) {
        for (const auto& target : liveTargets) {
            if (!target.available) continue;
            const bool sameTarget = !context.targetId.empty() && !target.targetId.empty()
                                        ? context.targetId == target.targetId
                                        : (target.appLabel == context.appLabel &&
                                           target.windowTitle == context.windowTitle);
            if (!sameTarget) continue;
            LiveOffer offer;
            offer.available = true;
            offer.targetId = target.targetId;
            offer.appLabel = target.appLabel;
            offer.windowTitle = target.windowTitle;
            return offer;
        }
        return std::nullopt;
    }

    // Searches recorded intervals in chronological order. Matching is literal substring over
    // normalized line text. Live availability is only an offer; opening live is separate.
    std::vector<HistorySearchResult> search(const std::wstring& query,
                                            const std::vector<LiveTarget>& liveTargets = {}) const {
        std::vector<HistorySearchResult> results;
        const std::wstring needle = normalize(query);
        if (needle.empty()) return results;
        for (const auto& interval : intervals_) {
            const ContentVersion* content = version(interval.version);
            if (!content) continue;
            std::size_t matchedLine = content->lines.size();
            std::wstring excerpt;
            for (std::size_t i = 0; i < content->lines.size(); ++i) {
                const std::wstring normalized = normalize(content->lines[i]);
                const std::size_t pos = normalized.find(needle);
                if (pos == std::wstring::npos) continue;
                matchedLine = i;
                excerpt = content->lines[i].substr(0, pos) + L"[" +
                          content->lines[i].substr(pos, needle.size()) + L"]" +
                          content->lines[i].substr(pos + needle.size());
                break;
            }
            if (matchedLine >= content->lines.size()) continue;
            HistorySearchResult result;
            result.query = query;
            result.interval = interval.interval;
            result.version = interval.version;
            result.firstSeen = interval.firstSeen;
            result.lastSeen = interval.lastSeen;
            result.timestamp = interval.firstSeen;
            result.appLabel = interval.appLabel;
            result.sourceRevision = interval.sourceRevision;
            result.matchedLine = content->lines[matchedLine];
            result.excerpt = excerpt;
            result.recordedContext = interval.context;
            if (const auto offer = offerFor(interval.context, liveTargets)) result.live = *offer;
            results.push_back(std::move(result));
        }
        return results;
    }

    // Opens the archived snapshot captured for a history result. Always available and never
    // navigates a live window.
    std::optional<RecordedScreen> openRecorded(const HistorySearchResult& result) const {
        const HistoryInterval* entry = interval(result.interval);
        if (!entry) return std::nullopt;
        const ContentVersion* content = version(entry->version);
        if (!content) return std::nullopt;
        RecordedScreen screen;
        screen.archived = true;
        screen.liveNavigation = false;
        screen.interval = entry->interval;
        screen.version = entry->version;
        screen.appLabel = entry->appLabel;
        screen.sourceRevision = entry->sourceRevision;
        screen.firstSeen = entry->firstSeen;
        screen.lastSeen = entry->lastSeen;
        screen.context = entry->context;
        screen.lines = content->lines;
        return screen;
    }

    // Separate live lookup: succeeds only when the recorded target is still available. The
    // live target is re-read as supplied by the caller; archived lines are never substituted.
    std::optional<LiveOpen> openLive(const HistorySearchResult& result,
                                     const std::vector<LiveTarget>& liveTargets) const {
        const auto offer = offerFor(result.recordedContext, liveTargets);
        if (!offer) return std::nullopt;
        for (const auto& target : liveTargets) {
            if (!target.available) continue;
            const bool sameTarget = !result.recordedContext.targetId.empty() &&
                                            !target.targetId.empty()
                                        ? result.recordedContext.targetId == target.targetId
                                        : (target.appLabel == result.recordedContext.appLabel &&
                                           target.windowTitle == result.recordedContext.windowTitle);
            if (!sameTarget) continue;
            LiveOpen open;
            open.liveNavigation = true;
            open.targetId = target.targetId;
            open.appLabel = target.appLabel;
            open.windowTitle = target.windowTitle;
            open.revision = target.revision;
            open.lines = target.lines;
            const std::wstring needle = normalize(result.query);
            for (const auto& line : target.lines) {
                const std::wstring normalized = normalize(line);
                if (normalized.find(needle) == std::wstring::npos) continue;
                open.phraseStillPresent = true;
                open.matchedLine = line;
                break;
            }
            return open;
        }
        return std::nullopt;
    }
};

}  // namespace vf
