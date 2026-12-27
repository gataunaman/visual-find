#pragma once
#include "selection.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// Feature 23 - live reconciliation harness around SelectionTracker.
//
// The tracker owns the stable selection key and the reconciliation rules (surviving provider
// identity first, mapped span for a known edit, unique nearby context, ties rejected). This
// header drives that tracker across live document re-reads and row insertion/removal and
// exposes one UI-facing status describing whether a highlight should be drawn or cleared.

// UI-facing result of reconciling the tracked selection after a live document change.
//   - `ordinal` is the current 1-based reading-order position while the occurrence exists, or the
//     former logical position once it was removed.
//   - `currentOrdinal` is empty when the occurrence no longer exists (removed / no selection),
//     and keeps the active position for an Ambiguous tie because the selection is left unchanged.
//   - `highlightVisible` says whether a highlight should be drawn now; `highlightCleared` says a
//     previously drawn highlight must be erased on this update.
struct SelectionUpdate {
    SelectionStatus status{SelectionStatus::None};
    bool highlightVisible{};
    bool highlightCleared{};
    bool removed{};
    bool ambiguous{};
    bool moved{};                                // ordinal changed relative to the previous state
    std::size_t ordinal{};                       // current ordinal, or former logical position
    std::optional<std::size_t> currentOrdinal{}; // nullopt once removed or with no selection
    std::size_t formerOrdinal{};                 // retained starting point for the next command
    std::size_t hitCount{};
    std::optional<SelectionKey> key{};
    std::vector<std::size_t> candidates{};       // zero-based tie indices when Ambiguous
    std::vector<std::wstring> excerpts{};
    std::wstring message{};
};

inline std::wstring selectionStatusLabel(SelectionStatus status) {
    switch (status) {
    case SelectionStatus::None: return L"none";
    case SelectionStatus::Preserved: return L"preserved";
    case SelectionStatus::Remapped: return L"remapped";
    case SelectionStatus::Removed: return L"removed";
    case SelectionStatus::Ambiguous: return L"ambiguous";
    }
    return L"unknown";
}

// Converts a tracker reconciliation into the UI highlight/removal status. `previousOrdinal` is the
// ordinal shown before this update, used only for the `moved` flag.
inline SelectionUpdate selectionUpdateFrom(const SelectionTracker& tracker,
                                           const Reconciliation& reconciliation,
                                           std::size_t hitCount,
                                           std::size_t previousOrdinal = 0) {
    SelectionUpdate update;
    update.status = reconciliation.status;
    update.removed = reconciliation.removed || tracker.removed();
    update.ambiguous = reconciliation.status == SelectionStatus::Ambiguous;
    update.hitCount = hitCount;
    update.formerOrdinal = tracker.formerOrdinal();
    update.highlightVisible = tracker.highlightActive();
    update.highlightCleared = reconciliation.highlightCleared ||
                              reconciliation.status == SelectionStatus::Removed;
    update.candidates = reconciliation.candidates;
    update.excerpts = reconciliation.excerpts;
    if (const SelectionKey* key = tracker.key()) update.key = *key;
    else update.key = reconciliation.key;
    if (update.removed || !update.key) {
        update.currentOrdinal.reset();
    } else {
        update.currentOrdinal = tracker.ordinal();
    }
    update.ordinal = update.currentOrdinal.value_or(update.formerOrdinal);
    update.moved = previousOrdinal != 0 && update.ordinal != previousOrdinal;
    update.message = reconciliation.message;
    if (update.message.empty()) {
        switch (reconciliation.status) {
        case SelectionStatus::None:
            update.message = L"no selection";
            break;
        case SelectionStatus::Preserved:
            update.message = L"selection preserved at " + std::to_wstring(update.ordinal) +
                             L" of " + std::to_wstring(hitCount);
            break;
        case SelectionStatus::Remapped:
            update.message = L"selection remapped to " + std::to_wstring(update.ordinal) +
                             L" of " + std::to_wstring(hitCount);
            break;
        case SelectionStatus::Ambiguous:
            update.message = L"ambiguous selection; selection unchanged";
            break;
        case SelectionStatus::Removed:
            update.message = L"selected occurrence removed; highlight cleared";
            break;
        }
    }
    return update;
}

// Keeps the current observed document (blocks in reading order + ordered hits for one query) and
// reconciles the tracked selection whenever the document is re-read or rows are inserted/removed.
// The harness never picks a substitute occurrence: a removed selection keeps its former logical
// position and reports that the highlight was cleared, even when identical rows remain.
class SelectionSync {
    std::vector<Block> blocks_;
    std::vector<Hit> hits_;
    std::wstring query_;
    SelectionTracker tracker_;
    std::size_t lastOrdinal_{};
    bool hasDocument_{};

    const Block* blockById(Id id) const {
        for (const auto& block : blocks_) if (block.id == id) return &block;
        return nullptr;
    }
    void recomputeHits() { hits_ = DocumentIndex(blocks_).find(query_); }
    SelectionUpdate commitReconciliation() {
        const Reconciliation result = tracker_.reconcile(blocks_, hits_);
        SelectionUpdate update = selectionUpdateFrom(tracker_, result, hits_.size(), lastOrdinal_);
        lastOrdinal_ = update.ordinal;
        return update;
    }
public:
    // Initial read: replaces the document and computes the ordered hit list for `query`. Any
    // previous selection is cleared.
    SelectionUpdate open(std::vector<Block> blocks, std::wstring query) {
        blocks_ = std::move(blocks);
        query_ = std::move(query);
        recomputeHits();
        tracker_.clear();
        lastOrdinal_ = 0;
        hasDocument_ = true;
        return selectionUpdateFrom(tracker_, Reconciliation{}, hits_.size(), 0);
    }

    // Full document re-read with the same query: replaces the blocks, recomputes the ordered hits
    // and reconciles the stored selection key against the new order.
    SelectionUpdate reread(std::vector<Block> blocks) {
        blocks_ = std::move(blocks);
        recomputeHits();
        return commitReconciliation();
    }

    // Document re-read where the caller supplies the new ordered hits (for example merged
    // provider + OCR hits that keep their own reading order).
    SelectionUpdate reread(std::vector<Block> blocks, std::vector<Hit> hits) {
        blocks_ = std::move(blocks);
        hits_ = std::move(hits);
        return commitReconciliation();
    }

    // Row insertion: `rows` are inserted starting at 0-based block index `beforeIndex`. Hits are
    // recomputed in the new reading order and the selection key is reconciled.
    SelectionUpdate insertRows(std::size_t beforeIndex, std::vector<Block> rows) {
        if (beforeIndex > blocks_.size()) beforeIndex = blocks_.size();
        blocks_.insert(blocks_.begin() + static_cast<std::ptrdiff_t>(beforeIndex),
                       rows.begin(), rows.end());
        recomputeHits();
        return commitReconciliation();
    }

    // Row removal by block identity: every block with `id` is removed, hits are recomputed and
    // the selection key is reconciled. Removing the selected row clears the highlight, retains
    // the former logical position and never substitutes an identical remaining row.
    SelectionUpdate removeBlock(Id id) {
        blocks_.erase(std::remove_if(blocks_.begin(), blocks_.end(),
                                     [&](const Block& block) { return block.id == id; }),
                      blocks_.end());
        recomputeHits();
        return commitReconciliation();
    }

    // Selects the occurrence at 1-based `ordinal` in the current ordered hit list.
    bool selectOrdinal(std::size_t ordinal) {
        if (ordinal == 0 || ordinal > hits_.size()) return false;
        const Hit& hit = hits_[ordinal - 1];
        const Block* block = blockById(hit.block);
        if (!block) return false;
        if (!tracker_.select(*block, hit, ordinal)) return false;
        lastOrdinal_ = ordinal;
        return true;
    }

    bool select(const Block& block, const Hit& hit, std::size_t ordinal) {
        if (!tracker_.select(block, hit, ordinal)) return false;
        lastOrdinal_ = ordinal;
        return true;
    }

    bool select(const SelectionKey& key, std::size_t ordinal) {
        if (!tracker_.select(key, ordinal)) return false;
        lastOrdinal_ = ordinal;
        return true;
    }

    void clearSelection() {
        tracker_.clear();
        lastOrdinal_ = 0;
    }

    // Reconciles the stored selection against the current document without changing it.
    SelectionUpdate reconcile() { return commitReconciliation(); }

    const std::vector<Block>& blocks() const { return blocks_; }
    const std::vector<Hit>& hits() const { return hits_; }
    const std::wstring& query() const { return query_; }
    const SelectionTracker& tracker() const { return tracker_; }
    bool hasDocument() const { return hasDocument_; }
};

}  // namespace vf
