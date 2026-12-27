#pragma once
#include "document.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Change classification and smallest reliable invalidation (PLANS.md 22)
// ---------------------------------------------------------------------------------------------

enum class ChangeClass { None, Translation, LocalEdit, Reflow, Replacement };

struct ChangeEvidence {
    bool textChanged{};
    bool layoutChanged{};
    bool fullReplacement{};
    bool targetRevisionChanged{};
    Id previousTargetRevision{};
    Id newTargetRevision{};
    std::int64_t translationY{};
};

inline ChangeClass classifyChange(const ChangeEvidence& evidence) {
    if (evidence.fullReplacement || evidence.targetRevisionChanged ||
        (evidence.newTargetRevision != 0 &&
         evidence.newTargetRevision != evidence.previousTargetRevision))
        return ChangeClass::Replacement;
    if (evidence.textChanged && !evidence.layoutChanged) return ChangeClass::LocalEdit;
    if (evidence.layoutChanged) return ChangeClass::Reflow;
    if (evidence.translationY != 0) return ChangeClass::Translation;
    return ChangeClass::None;
}

struct TranslationOutcome {
    ChangeClass kind{ChangeClass::Translation};
    bool contentReused{true};
    bool reindexed{false};
    int appliedDx{}, appliedDy{};
    std::int64_t paneShiftX{}, paneShiftY{};
    Id documentRevision{};
    std::size_t blocksReused{};
};

struct LocalEditGeometry {
    bool hasEditRect{};
    Box editRect{};
    std::vector<Box> lineBoxes{};  // line boxes of the edited block, if known
    int lineTolerancePx{2};
};

struct LocalEditOutcome {
    ChangeClass kind{ChangeClass::LocalEdit};
    bool applied{false};
    bool extractionFailed{false};
    Id documentRevision{};
    Id blockId{};
    Id blockRevision{};
    std::vector<Id> dirtyBlocks{};
    std::vector<Id> neighborBlocks{};
    bool hasDirtyRect{false};
    Box dirtyRect{};
    bool expandedToCompleteLines{false};
    std::size_t phraseBoundariesRecomputed{};
    std::size_t removedPostings{};
    std::size_t addedPostings{};
    std::vector<Id> unreadBlocks{};
};

struct ReflowOutcome {
    ChangeClass kind{ChangeClass::Reflow};
    Id documentRevision{};
    std::vector<Id> reflowedBlocks{};
    std::vector<Id> providerTextRetained{};
    std::vector<Id> blocksRequiringVisualRefresh{};
    std::vector<Id> visualLocationsDropped{};
    std::size_t droppedVisualLocators{};
    std::size_t phraseBoundariesRecomputed{};
};

enum class BatchStep { RemoveOldPostings, AddNewText, RecomputePhraseBoundaries, Publish };

struct ReplacementOutcome {
    ChangeClass kind{ChangeClass::Replacement};
    bool committed{false};
    Id retiredRevision{};
    Id newRevision{};
    Id documentRevision{};
    std::size_t removedPostings{};
    std::size_t addedPostings{};
    std::size_t addedBlocks{};
    std::size_t recomputedBoundaries{};
    std::vector<Id> unreadBlocks{};
    std::vector<BatchStep> steps{};
    Id publishedRevision{};
    bool oldTargetRetired{false};
};

// Live document model: owns blocks, reading joins, unread blocks, visual staleness, pane
// transforms and the committed DocumentIndex. Every mutation is staged and published atomically.
class LiveDocument {
    Id targetRevision_{};
    Id documentRevision_{};
    std::vector<Block> blocks_;
    std::vector<ReadingJoin> joins_;
    std::set<Id> unread_;
    std::map<Id, std::wstring> unreadReasons_;
    std::set<Id> visualStale_;
    std::set<Id> retiredRevisions_;
    std::map<Id, std::pair<int, int>> paneTransforms_;
    std::map<Id, std::vector<Box>> lineBoxes_;
    std::map<Id, Box> blockBounds_;
    DocumentIndex index_;

    std::uint64_t translations_{};
    std::uint64_t localEdits_{};
    std::uint64_t reflows_{};
    std::uint64_t replacements_{};
    std::uint64_t extractionFailures_{};

    std::size_t blockIndex(Id id) const {
        for (std::size_t i = 0; i < blocks_.size(); ++i)
            if (blocks_[i].id == id) return i;
        return blocks_.size();
    }

    static std::size_t postingsOf(const std::vector<Block>& blocks, const std::set<Id>& unread) {
        std::size_t total = 0;
        for (const auto& block : blocks) {
            if (unread.count(block.id)) continue;
            total += block.normalized.size();
        }
        return total;
    }
    std::size_t currentPostings() const { return postingsOf(blocks_, unread_); }

    void rebuild() {
        std::vector<Block> searchable;
        searchable.reserve(blocks_.size());
        for (const auto& block : blocks_)
            if (!unread_.count(block.id)) searchable.push_back(block);
        std::vector<ReadingJoin> joins;
        joins.reserve(joins_.size());
        for (const auto& join : joins_)
            if (!unread_.count(join.before) && !unread_.count(join.after)) joins.push_back(join);
        index_ = DocumentIndex(std::move(searchable), std::move(joins));
    }

    void rebuildGeometryFromLocators() {
        lineBoxes_.clear();
        blockBounds_.clear();
        for (const auto& block : blocks_) {
            bool have = false;
            Box bounds{};
            for (const auto& locator : block.locations) {
                if (const auto* visual = std::get_if<VisualRef>(&locator)) {
                    const Box box{double(visual->x), double(visual->y), double(visual->width),
                                  double(visual->height)};
                    if (box.width <= 0 || box.height <= 0) continue;
                    if (!have) {
                        bounds = box;
                        have = true;
                    } else {
                        bounds = unite(bounds, box);
                    }
                }
            }
            if (have) blockBounds_[block.id] = bounds;
        }
    }

    static bool boxesOverlap(const Box& a, const Box& b) {
        return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height &&
               b.y < a.y + a.height;
    }

public:
    LiveDocument() = default;

    void setDocument(Id targetRevision, std::vector<Block> blocks,
                     std::vector<ReadingJoin> joins = {}) {
        targetRevision_ = targetRevision;
        blocks_ = std::move(blocks);
        joins_ = std::move(joins);
        unread_.clear();
        unreadReasons_.clear();
        visualStale_.clear();
        retiredRevisions_.clear();
        paneTransforms_.clear();
        documentRevision_ = 1;
        rebuildGeometryFromLocators();
        rebuild();
    }

    void setBlockLines(Id blockId, std::vector<Box> lines) {
        lineBoxes_[blockId] = std::move(lines);
    }
    void setBlockBounds(Id blockId, Box bounds) { blockBounds_[blockId] = bounds; }

    // ---- inspection ----
    Id targetRevision() const { return targetRevision_; }
    Id documentRevision() const { return documentRevision_; }
    const std::vector<Block>& blocks() const { return blocks_; }
    const std::vector<ReadingJoin>& joins() const { return joins_; }
    std::vector<Hit> find(const std::wstring& query) const { return index_.find(query); }
    const Block* block(Id id) const {
        const std::size_t index = blockIndex(id);
        return index < blocks_.size() ? &blocks_[index] : nullptr;
    }
    bool isUnread(Id blockId) const { return unread_.count(blockId) != 0; }
    std::wstring unreadReason(Id blockId) const {
        const auto found = unreadReasons_.find(blockId);
        return found == unreadReasons_.end() ? std::wstring{} : found->second;
    }
    std::vector<Id> unreadBlocks() const { return std::vector<Id>(unread_.begin(), unread_.end()); }
    bool isVisualStale(Id blockId) const { return visualStale_.count(blockId) != 0; }
    bool isNavigable(Id blockId) const {
        return blockIndex(blockId) < blocks_.size() && !isUnread(blockId) && !isVisualStale(blockId);
    }
    bool isRevisionRetired(Id revision) const { return retiredRevisions_.count(revision) != 0; }
    std::pair<int, int> visualOffset(Id pane) const {
        const auto found = paneTransforms_.find(pane);
        return found == paneTransforms_.end() ? std::make_pair(0, 0) : found->second;
    }
    std::size_t postingCount() const { return currentPostings(); }
    std::uint64_t translationCount() const { return translations_; }
    std::uint64_t localEditCount() const { return localEdits_; }
    std::uint64_t reflowCount() const { return reflows_; }
    std::uint64_t replacementCount() const { return replacements_; }
    std::uint64_t extractionFailureCount() const { return extractionFailures_; }

    // Translation reuses indexed content; only the pane transform changes.
    TranslationOutcome applyTranslation(Id pane, int dx, int dy) {
        auto& shift = paneTransforms_[pane];
        shift.first += dx;
        shift.second += dy;
        ++translations_;
        TranslationOutcome outcome;
        outcome.appliedDx = dx;
        outcome.appliedDy = dy;
        outcome.paneShiftX = shift.first;
        outcome.paneShiftY = shift.second;
        outcome.documentRevision = documentRevision_;
        outcome.blocksReused = blocks_.size();
        return outcome;
    }

    // Local edit: expands the dirty area to complete lines plus neighboring phrase boundaries,
    // updates the block revision and recomputes crossing phrase hits before publishing.
    LocalEditOutcome applyLocalEdit(Id blockId, Id newRevision, const std::wstring& newText,
                                    const LocalEditGeometry& geometry = {},
                                    bool extractionFailed = false,
                                    const std::wstring& failureReason = {}) {
        LocalEditOutcome outcome;
        outcome.blockId = blockId;
        const std::size_t index = blockIndex(blockId);
        if (index >= blocks_.size()) return outcome;

        // Neighboring phrase boundaries: blocks joined to the edited block in either direction.
        std::set<Id> neighbors;
        for (const auto& join : joins_) {
            if (!join.joinable()) continue;
            if (join.before == blockId && join.after != blockId &&
                blockIndex(join.after) < blocks_.size())
                neighbors.insert(join.after);
            if (join.after == blockId && join.before != blockId &&
                blockIndex(join.before) < blocks_.size())
                neighbors.insert(join.before);
        }
        std::set<Id> dirty;
        dirty.insert(blockId);
        for (Id neighbor : neighbors)
            if (!unread_.count(neighbor)) dirty.insert(neighbor);
        outcome.dirtyBlocks.assign(dirty.begin(), dirty.end());
        outcome.neighborBlocks.assign(neighbors.begin(), neighbors.end());

        // Dirty rectangle: complete line boxes of the edited block intersecting the raw edit
        // rectangle, plus the neighboring blocks' boxes.
        bool haveDirty = false;
        Box dirtyBox{};
        auto addBox = [&](const Box& box) {
            if (box.width <= 0 || box.height <= 0) return;
            if (!haveDirty) {
                dirtyBox = box;
                haveDirty = true;
            } else {
                dirtyBox = unite(dirtyBox, box);
            }
        };
        std::vector<Box> editedLines;
        if (!geometry.lineBoxes.empty()) {
            editedLines = geometry.lineBoxes;
        } else {
            const auto found = lineBoxes_.find(blockId);
            if (found != lineBoxes_.end()) editedLines = found->second;
        }
        if (geometry.hasEditRect && !editedLines.empty()) {
            const double pad = double(std::max(1, geometry.lineTolerancePx));
            const Box probe{geometry.editRect.x - pad, geometry.editRect.y - pad,
                            geometry.editRect.width + 2.0 * pad,
                            geometry.editRect.height + 2.0 * pad};
            std::vector<Box> selected;
            for (const auto& line : editedLines)
                if (boxesOverlap(line, probe)) selected.push_back(line);
            if (selected.empty()) selected = editedLines;
            for (const auto& line : selected) addBox(line);
            outcome.expandedToCompleteLines = !selected.empty();
        } else {
            for (const auto& line : editedLines) addBox(line);
        }
        if (!haveDirty) {
            const auto found = blockBounds_.find(blockId);
            if (found != blockBounds_.end()) addBox(found->second);
        }
        for (Id neighbor : neighbors) {
            const auto lines = lineBoxes_.find(neighbor);
            if (lines != lineBoxes_.end()) {
                for (const auto& line : lines->second) addBox(line);
            } else {
                const auto bounds = blockBounds_.find(neighbor);
                if (bounds != blockBounds_.end()) addBox(bounds->second);
            }
        }
        outcome.hasDirtyRect = haveDirty;
        if (haveDirty) outcome.dirtyRect = dirtyBox;

        std::size_t boundaries = 0;
        for (const auto& join : joins_)
            if (join.joinable() && (dirty.count(join.before) || dirty.count(join.after)))
                ++boundaries;
        outcome.phraseBoundariesRecomputed = boundaries;

        if (extractionFailed) {
            outcome.applied = true;
            outcome.extractionFailed = true;
            outcome.removedPostings = blocks_[index].normalized.size();
            outcome.addedPostings = 0;
            unread_.insert(blockId);
            unreadReasons_[blockId] =
                failureReason.empty() ? L"extraction failed" : failureReason;
            outcome.unreadBlocks.push_back(blockId);
            // Phrase boundaries touching an unread block are no longer trustworthy.
            joins_.erase(std::remove_if(joins_.begin(), joins_.end(),
                                        [blockId](const ReadingJoin& join) {
                                            return join.before == blockId || join.after == blockId;
                                        }),
                         joins_.end());
            visualStale_.erase(blockId);
            rebuild();
            ++extractionFailures_;
            ++localEdits_;
            ++documentRevision_;
            outcome.blockRevision = blocks_[index].revision;
            outcome.documentRevision = documentRevision_;
            return outcome;
        }

        const Id resolvedRevision =
            newRevision != 0 ? newRevision : blocks_[index].revision + 1;
        const Block oldBlock = blocks_[index];
        outcome.removedPostings = oldBlock.normalized.size();
        blocks_[index] = makeBlock(oldBlock.id, oldBlock.pane, resolvedRevision, newText,
                                   oldBlock.locations);
        outcome.addedPostings = blocks_[index].normalized.size();
        outcome.blockRevision = resolvedRevision;
        if (unread_.count(blockId)) {
            unread_.erase(blockId);
            unreadReasons_.erase(blockId);
        }
        visualStale_.erase(blockId);
        rebuild();
        outcome.applied = true;
        ++localEdits_;
        ++documentRevision_;
        outcome.documentRevision = documentRevision_;
        return outcome;
    }

    // Reflow: provider text stays valid, stale visual locations are dropped. Provider-valid
    // blocks remain navigable; visual-only blocks keep their text for search but require a fresh
    // visual observation before navigation.
    ReflowOutcome applyReflow(const std::vector<Id>& reflowedBlockIds,
                              std::vector<ReadingJoin> newJoins = {},
                              bool replaceJoins = false) {
        ReflowOutcome outcome;
        std::set<Id> reflowed;
        for (Id id : reflowedBlockIds) {
            const std::size_t index = blockIndex(id);
            if (index >= blocks_.size()) continue;
            reflowed.insert(id);
            outcome.reflowedBlocks.push_back(id);
            Block& block = blocks_[index];
            std::vector<Locator> kept;
            bool hasProvider = false;
            std::size_t dropped = 0;
            for (const auto& locator : block.locations) {
                if (std::holds_alternative<VisualRef>(locator)) {
                    ++dropped;
                } else {
                    hasProvider = true;
                    kept.push_back(locator);
                }
            }
            if (dropped > 0) {
                outcome.visualLocationsDropped.push_back(id);
                outcome.droppedVisualLocators += dropped;
                block.locations = std::move(kept);
            }
            if (hasProvider) {
                outcome.providerTextRetained.push_back(id);
                visualStale_.erase(id);
            } else {
                visualStale_.insert(id);
                outcome.blocksRequiringVisualRefresh.push_back(id);
            }
        }
        if (replaceJoins) joins_ = std::move(newJoins);
        std::size_t boundaries = 0;
        for (const auto& join : joins_)
            if (join.joinable() && (reflowed.count(join.before) || reflowed.count(join.after)))
                ++boundaries;
        outcome.phraseBoundariesRecomputed = boundaries;
        rebuild();
        ++reflows_;
        ++documentRevision_;
        outcome.documentRevision = documentRevision_;
        return outcome;
    }

    // Marks extraction failure for an existing block: its stale text is removed from the index
    // and the block becomes unread rather than serving stale hits.
    void markExtractionFailure(Id blockId, std::wstring reason = {}) {
        const std::size_t index = blockIndex(blockId);
        if (index >= blocks_.size()) return;
        unread_.insert(blockId);
        unreadReasons_[blockId] = reason.empty() ? L"extraction failed" : std::move(reason);
        joins_.erase(std::remove_if(joins_.begin(), joins_.end(),
                                    [blockId](const ReadingJoin& join) {
                                        return join.before == blockId || join.after == blockId;
                                    }),
                     joins_.end());
        rebuild();
        ++extractionFailures_;
        ++documentRevision_;
    }

    // Replacement: one batch. Old postings are removed, new text is added, adjacent phrase
    // boundaries recomputed, and only then is the new result list published under a new target
    // revision; the old target revision is retired.
    ReplacementOutcome replaceDocument(Id newTargetRevision, std::vector<Block> newBlocks,
                                       std::vector<ReadingJoin> newJoins = {},
                                       const std::vector<Id>& extractionFailedBlocks = {},
                                       const std::wstring& failureReason = {}) {
        ReplacementOutcome outcome;
        outcome.newRevision = newTargetRevision;
        if (newTargetRevision == 0 || newTargetRevision == targetRevision_) return outcome;

        const Id oldRevision = targetRevision_;
        outcome.retiredRevision = oldRevision;
        outcome.steps.push_back(BatchStep::RemoveOldPostings);
        outcome.removedPostings = currentPostings();

        // Stage everything without touching published state.
        std::vector<Block> stagedBlocks = std::move(newBlocks);
        std::vector<ReadingJoin> stagedJoins = std::move(newJoins);
        std::set<Id> stagedUnread;
        std::map<Id, std::wstring> stagedReasons;
        const std::wstring reason = failureReason.empty() ? L"extraction failed" : failureReason;
        for (Id id : extractionFailedBlocks) {
            for (const auto& block : stagedBlocks) {
                if (block.id == id) {
                    stagedUnread.insert(id);
                    stagedReasons[id] = reason;
                    outcome.unreadBlocks.push_back(id);
                    break;
                }
            }
        }
        outcome.steps.push_back(BatchStep::AddNewText);
        outcome.addedBlocks = stagedBlocks.size();
        outcome.addedPostings = postingsOf(stagedBlocks, stagedUnread);

        std::vector<Block> searchable;
        searchable.reserve(stagedBlocks.size());
        for (const auto& block : stagedBlocks)
            if (!stagedUnread.count(block.id)) searchable.push_back(block);
        std::vector<ReadingJoin> stagedJoinsFiltered;
        stagedJoinsFiltered.reserve(stagedJoins.size());
        for (const auto& join : stagedJoins)
            if (!stagedUnread.count(join.before) && !stagedUnread.count(join.after))
                stagedJoinsFiltered.push_back(join);
        DocumentIndex stagedIndex(std::move(searchable), std::move(stagedJoinsFiltered));
        outcome.recomputedBoundaries = stagedJoins.size();
        outcome.steps.push_back(BatchStep::RecomputePhraseBoundaries);

        // Single publish swap.
        blocks_ = std::move(stagedBlocks);
        joins_ = std::move(stagedJoins);
        unread_ = std::move(stagedUnread);
        unreadReasons_ = std::move(stagedReasons);
        visualStale_.clear();
        paneTransforms_.clear();
        retiredRevisions_.insert(oldRevision);
        index_ = std::move(stagedIndex);
        targetRevision_ = newTargetRevision;
        ++documentRevision_;
        rebuildGeometryFromLocators();
        outcome.steps.push_back(BatchStep::Publish);
        outcome.publishedRevision = targetRevision_;
        outcome.committed = true;
        outcome.documentRevision = documentRevision_;
        outcome.oldTargetRetired = retiredRevisions_.count(oldRevision) != 0;
        ++replacements_;
        return outcome;
    }
};

}  // namespace vf
