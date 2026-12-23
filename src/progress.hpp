#pragma once
#include "document.hpp"
#include "selection.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vf {

// Direction the next command would search. Down is reading order forward ("below").
enum class SearchDirection { Down, Up };

// Why publishing stopped or whether it is still running. Coverage and recognition quality stay
// separate: Complete means traversal finished, not that every pixel was recognized.
enum class StopReason {
    Searching,        // still in progress; earlier or later content may remain
    Complete,         // selected scope traversed and processed
    BoundaryReached,  // one boundary reached from the middle; the opposite side is unsearched
    OcrFailure,       // traversal ended with at least one unread recognition-failure region
    UserStopped,      // stopped on an explicit user request
    TimeBudget,       // endless feed or time budget expired; resumable
    NoMovement,       // repeated stationary captures; the document end is not proven
};

enum class ProgressDisplay {
    Searching,         // "3 of 8 found · searching below"
    Boundary,          // "8 found · top unsearched"
    UnreadRegion,      // "8 found · 1 unread region"
    NoHitsIncomplete,  // "0 found in scanned area"
    Complete,          // "3 of 24 · scan complete"
    Stopped,           // extension for UserStopped
    Paused,            // extension for TimeBudget
    NoMovement,        // extension for NoMovement
};

// Half-open verified extent in document coordinates. An observed extent is not automatically a
// successfully processed one.
struct CoverageInterval {
    std::int64_t begin{}, end{};
    bool empty() const { return end <= begin; }
    bool operator==(const CoverageInterval&) const = default;
};

// A known gap or region whose recognition failed. `recognitionFailure` marks OCR failures as
// opposed to simply unexplored content.
struct UnreadRegion {
    std::int64_t begin{}, end{};
    bool recognitionFailure{};
    std::wstring reason;
    bool operator==(const UnreadRegion&) const = default;
};

// Immutable-ish progress snapshot published by the search session. The selected key does not
// change when earlier hits are discovered; only selectedOrdinal follows the current reading order.
struct ProgressSnapshot {
    std::size_t confirmedHits{};
    std::optional<std::size_t> selectedOrdinal{};  // 1-based ordinal in current reading order
    std::optional<Hit> selectedHit{};
    std::optional<SelectionKey> selectedKey{};
    SearchDirection direction{SearchDirection::Down};
    std::vector<CoverageInterval> coverage;
    std::vector<UnreadRegion> unread;
    std::size_t recognitionFailures{};
    StopReason stop{StopReason::Searching};
    bool selectionRemoved{};
};

// 1-based ordinal of the active occurrence in `orderedHits`, if its exact key span is present.
inline std::optional<std::size_t> ordinalOf(const std::vector<Hit>& orderedHits, const SelectionKey& key) {
    for (std::size_t i = 0; i < orderedHits.size(); ++i)
        if (orderedHits[i].block == key.block && orderedHits[i].begin == key.begin &&
            orderedHits[i].end == key.end)
            return i + 1;
    return std::nullopt;
}

// Refreshes hit count, selected id/key and ordinal from the tracker and current hit list. Newly
// discovered earlier hits change selectedOrdinal but leave selectedKey/selectedHit identity fixed.
inline void syncSelection(ProgressSnapshot& snapshot, const SelectionTracker& tracker,
                          const std::vector<Hit>& orderedHits) {
    snapshot.confirmedHits = orderedHits.size();
    snapshot.selectionRemoved = tracker.removed();
    snapshot.selectedHit.reset();
    snapshot.selectedOrdinal.reset();
    snapshot.selectedKey.reset();
    if (const SelectionKey* key = tracker.key())
        snapshot.selectedKey = *key;
    if (tracker.removed() || !tracker.key()) return;
    if (const auto ordinal = ordinalOf(orderedHits, *tracker.key())) {
        snapshot.selectedOrdinal = *ordinal;
        snapshot.selectedHit = orderedHits[*ordinal - 1];
    }
}

// Classifies a snapshot into one of the display states from the plan table, plus explicit
// extensions for stopped/paused/no-movement endings.
inline ProgressDisplay progressDisplay(const ProgressSnapshot& snapshot) {
    if (snapshot.stop == StopReason::Complete) return ProgressDisplay::Complete;
    if (snapshot.confirmedHits == 0) return ProgressDisplay::NoHitsIncomplete;
    switch (snapshot.stop) {
    case StopReason::OcrFailure: return ProgressDisplay::UnreadRegion;
    case StopReason::BoundaryReached: return ProgressDisplay::Boundary;
    case StopReason::UserStopped: return ProgressDisplay::Stopped;
    case StopReason::TimeBudget: return ProgressDisplay::Paused;
    case StopReason::NoMovement: return ProgressDisplay::NoMovement;
    case StopReason::Searching:
    case StopReason::Complete:
        return ProgressDisplay::Searching;
    }
    return ProgressDisplay::Searching;
}

// Maps a snapshot to its display text. Uses the middle dot with surrounding spaces, e.g.
// "3 of 8 found · searching below". Direction is "below"/"above" for SearchDirection Down/Up;
// the boundary label is "top unsearched" after a downward search and "bottom unsearched" upward.
inline std::wstring formatProgress(const ProgressSnapshot& snapshot) {
    const std::wstring dot = L" \u00B7 ";
    const std::wstring count = std::to_wstring(snapshot.confirmedHits);
    const bool down = snapshot.direction == SearchDirection::Down;
    switch (progressDisplay(snapshot)) {
    case ProgressDisplay::Complete: {
        if (snapshot.confirmedHits == 0) return L"0 found" + dot + L"scan complete";
        const std::size_t ordinal = snapshot.selectedOrdinal.value_or(1);
        return std::to_wstring(ordinal) + L" of " + count + dot + L"scan complete";
    }
    case ProgressDisplay::NoHitsIncomplete:
        return L"0 found in scanned area";
    case ProgressDisplay::Boundary:
        return count + L" found" + dot + (down ? L"top unsearched" : L"bottom unsearched");
    case ProgressDisplay::UnreadRegion: {
        std::size_t regions = snapshot.unread.empty() ? snapshot.recognitionFailures
                                                      : snapshot.unread.size();
        if (regions == 0) regions = 1;
        return count + L" found" + dot + std::to_wstring(regions) + L" unread region" +
               (regions == 1 ? L"" : L"s");
    }
    case ProgressDisplay::Stopped: {
        const std::size_t ordinal = snapshot.selectedOrdinal.value_or(1);
        return std::to_wstring(ordinal) + L" of " + count + L" found" + dot + L"stopped";
    }
    case ProgressDisplay::Paused: {
        const std::size_t ordinal = snapshot.selectedOrdinal.value_or(1);
        return std::to_wstring(ordinal) + L" of " + count + L" found" + dot + L"paused";
    }
    case ProgressDisplay::NoMovement:
        return count + L" found" + dot + L"no further movement detected";
    case ProgressDisplay::Searching:
    default: {
        const std::size_t ordinal = snapshot.selectedOrdinal.value_or(1);
        return std::to_wstring(ordinal) + L" of " + count + L" found" + dot +
               (down ? L"searching below" : L"searching above");
    }
    }
}

}  // namespace vf
