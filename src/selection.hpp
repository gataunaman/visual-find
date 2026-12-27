#pragma once
#include "document.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vf {

// Stable identity of a selected occurrence. A vector index is only its current display
// position; this key survives reordering and rows/hits being inserted or removed.
struct SelectionKey {
    Id block{};                 // provider block identity
    std::uint32_t begin{}, end{};        // half-open span in normalized text
    std::uint32_t sourceBegin{}, sourceEnd{};  // mapped span in original source text
    std::wstring leftContext, rightContext;    // short normalized context around the span
    bool operator==(const SelectionKey&) const = default;
};

inline std::uint32_t sourceOffsetFor(const Block& block, std::uint32_t normalizedOffset) {
    if (normalizedOffset < block.originalOffsets.size()) return block.originalOffsets[normalizedOffset];
    return normalizedOffset;
}

// Source interval covered by a normalized hit span. Prefers the per-character source intervals
// so expansion/combining characters map to their full original source interval.
inline std::pair<std::uint32_t, std::uint32_t> selectionSourceSpan(const Block& block,
                                                                   const Hit& hit) {
    if (const auto span = sourceSpanFor(block, hit.begin, hit.end))
        return {span->begin, span->end};
    return {sourceOffsetFor(block, hit.begin), sourceOffsetFor(block, hit.end)};
}

// Short excerpt around a hit for ambiguity reports ("...left[matched]right..."), trimmed at
// normalized character boundaries. This never draws geometry; it only disambiguates candidates.
inline std::wstring selectionExcerpt(const Block& block, const Hit& hit,
                                     std::size_t context = 16) {
    const std::size_t begin = std::min<std::size_t>(hit.begin, block.normalized.size());
    const std::size_t end = std::min<std::size_t>(hit.end, block.normalized.size());
    const std::size_t start = begin > context ? begin - context : 0;
    const std::size_t finish = std::min(block.normalized.size(), end + context);
    std::wstring excerpt;
    if (start > 0) excerpt += L"\u2026";
    excerpt += block.normalized.substr(start, begin - start);
    excerpt += L"[";
    excerpt += block.normalized.substr(begin, end - begin);
    excerpt += L"]";
    excerpt += block.normalized.substr(end, finish - end);
    if (finish < block.normalized.size()) excerpt += L"\u2026";
    return excerpt;
}

// Builds the stable key for one hit. `context` is the number of normalized characters kept on
// each side; defaults to 8, matching a short line fragment.
inline SelectionKey makeSelectionKey(const Block& block, const Hit& hit, std::size_t context = 8) {
    SelectionKey key;
    key.block = hit.block;
    key.begin = hit.begin;
    key.end = hit.end;
    const auto source = selectionSourceSpan(block, hit);
    key.sourceBegin = source.first;
    key.sourceEnd = source.second;
    const std::size_t n = block.normalized.size();
    const std::size_t begin = std::min<std::size_t>(hit.begin, n);
    const std::size_t end = std::min<std::size_t>(hit.end, n);
    const std::size_t leftStart = begin > context ? begin - context : 0;
    key.leftContext = block.normalized.substr(leftStart, begin - leftStart);
    key.rightContext = block.normalized.substr(end, std::min(context, n - end));
    return key;
}

enum class SelectionStatus {
    None,       // no selection is tracked
    Preserved,  // same block identity and span found again; ordinal may have changed
    Remapped,   // same block identity, span moved by an edit or matched by unique context
    Removed,    // selected occurrence disappeared; highlight must be cleared, no substitute
    Ambiguous,  // multiple equally plausible candidates; selection left unchanged
};

// Result of reconciling the stored key against a new ordered hit list. `ordinal` is 1-based in
// the current reading order when Preserved/Remapped, the former logical position when Removed or
// Ambiguous.
struct Reconciliation {
    SelectionStatus status{SelectionStatus::None};
    std::size_t ordinal{};
    std::optional<SelectionKey> key;
    bool highlightCleared{};
    bool removed{};
    std::vector<std::size_t> candidates;  // zero-based indices for an Ambiguous tie
    std::vector<std::wstring> excerpts;   // short context excerpts for each ambiguous candidate
    std::wstring message;
};

// Tracks one selected occurrence across index changes. Reconciling never guesses between
// equally plausible hits and never substitutes another occurrence of the same text when the
// selected one is gone.
class SelectionTracker {
    std::optional<SelectionKey> key_;
    std::size_t ordinal_{};  // 1-based current reading-order ordinal
    bool highlight_{};
    bool removed_{};
public:
    // Selects the occurrence described by `block`/`hit`. `ordinal` is its 1-based position in the
    // current ordered hit list.
    bool select(const Block& block, const Hit& hit, std::size_t ordinal) {
        return select(makeSelectionKey(block, hit), ordinal);
    }
    bool select(SelectionKey key, std::size_t ordinal) {
        if (key.block == 0) return false;
        key_ = std::move(key);
        ordinal_ = ordinal;
        removed_ = false;
        highlight_ = true;
        return true;
    }
    void clear() {
        key_.reset();
        ordinal_ = 0;
        highlight_ = false;
        removed_ = false;
    }

    bool hasSelection() const { return key_.has_value(); }
    bool removed() const { return removed_; }
    bool highlightActive() const { return highlight_ && !removed_; }
    void setHighlight(bool on) { highlight_ = on && !removed_; }
    void clearHighlight() { highlight_ = false; }

    // Current 1-based ordinal while the selection is still present; nullopt once removed.
    std::optional<std::size_t> ordinal() const {
        if (!key_ || removed_) return std::nullopt;
        return ordinal_;
    }
    // Former logical position kept as the starting point for the next command.
    std::size_t formerOrdinal() const { return ordinal_; }
    const SelectionKey* key() const { return key_ ? &*key_ : nullptr; }

    // Reconciles the stored key against the new ordered hit list.
    //   1. same block identity and normalized span (surviving provider identity),
    //   2. same block identity with the mapped source span still present (known text edit),
    //   3. unique left/right context match within that block,
    //   otherwise the occurrence is reported Removed and its highlight state is cleared.
    // Any tie is reported Ambiguous with the competing indices and leaves the selection alone.
    Reconciliation reconcile(const std::vector<Block>& blocks, const std::vector<Hit>& hits) {
        Reconciliation result;
        result.ordinal = ordinal_;
        result.key = key_;
        if (!key_) {
            result.status = SelectionStatus::None;
            return result;
        }
        const SelectionKey target = *key_;
        auto blockFor = [&](Id id) -> const Block* {
            for (const auto& block : blocks) if (block.id == id) return &block;
            return nullptr;
        };
        auto contextMatches = [&](const Block* block, const Hit& hit) {
            if (!block || hit.begin > hit.end || hit.end > block->normalized.size()) return false;
            const SelectionKey candidate = makeSelectionKey(*block, hit);
            return (hit.end - hit.begin) == (target.end - target.begin) &&
                   candidate.leftContext == target.leftContext &&
                   candidate.rightContext == target.rightContext;
        };
        auto ambiguous = [&](std::vector<std::size_t> candidates) {
            result.status = SelectionStatus::Ambiguous;
            result.candidates = std::move(candidates);
            result.message = L"ambiguous selection: " +
                             std::to_wstring(result.candidates.size()) +
                             L" equally plausible occurrences; selection unchanged";
            for (std::size_t index : result.candidates) {
                if (index >= hits.size()) continue;
                if (const Block* candidate = blockFor(hits[index].block)) {
                    const auto excerpt = selectionExcerpt(*candidate, hits[index]);
                    result.excerpts.push_back(excerpt);
                    result.message += L" | " + excerpt;
                }
            }
            return result;
        };
        auto acceptAt = [&](std::size_t index, SelectionStatus status) {
            if (status == SelectionStatus::Remapped) {
                if (const Block* block = blockFor(hits[index].block))
                    key_ = makeSelectionKey(*block, hits[index]);
            }
            ordinal_ = index + 1;
            removed_ = false;
            result.status = status;
            result.ordinal = ordinal_;
            result.key = key_;
            return result;
        };

        // 1. Surviving provider identity: same block and span.
        std::vector<std::size_t> exact;
        for (std::size_t i = 0; i < hits.size(); ++i)
            if (hits[i].block == target.block && hits[i].begin == target.begin && hits[i].end == target.end)
                exact.push_back(i);
        if (exact.size() == 1) return acceptAt(exact[0], SelectionStatus::Preserved);
        if (exact.size() > 1) return ambiguous(std::move(exact));

        const Block* block = blockFor(target.block);
        if (block) {
            // 2. Mapped span from a known edit inside the same block.
            std::vector<std::size_t> mapped;
            for (std::size_t i = 0; i < hits.size(); ++i) {
                const Hit& hit = hits[i];
                if (hit.block != target.block || hit.begin >= hit.end ||
                    hit.end > block->normalized.size()) continue;
                const auto source = selectionSourceSpan(*block, hit);
                if (source.first == target.sourceBegin && source.second == target.sourceEnd &&
                    contextMatches(block, hit))
                    mapped.push_back(i);
            }
            if (mapped.size() == 1) return acceptAt(mapped[0], SelectionStatus::Remapped);
            if (mapped.size() > 1) return ambiguous(std::move(mapped));

            // 3. Unique context match nearby, still within the same block identity.
            std::vector<std::size_t> contextual;
            for (std::size_t i = 0; i < hits.size(); ++i)
                if (hits[i].block == target.block && contextMatches(block, hits[i]))
                    contextual.push_back(i);
            if (contextual.size() == 1) return acceptAt(contextual[0], SelectionStatus::Remapped);
            if (contextual.size() > 1) return ambiguous(std::move(contextual));

            // 4. Known edit before/after the selection inside one block: an inserted or removed
            // prefix shifts offsets and changes one side's context window, while the other side
            // (and the matched length) still agrees. Accept only a unique candidate; genuinely
            // repeated text remains ambiguous/removed rather than guessed.
            std::vector<std::size_t> oneSided;
            for (std::size_t i = 0; i < hits.size(); ++i) {
                const Hit& hit = hits[i];
                if (hit.block != target.block || hit.begin >= hit.end ||
                    hit.end > block->normalized.size() ||
                    (hit.end - hit.begin) != (target.end - target.begin))
                    continue;
                const SelectionKey candidate = makeSelectionKey(*block, hit);
                const bool rightAgrees = !target.rightContext.empty() &&
                                         candidate.rightContext == target.rightContext;
                const bool leftAgrees = !target.leftContext.empty() &&
                                        candidate.leftContext == target.leftContext;
                if (rightAgrees || leftAgrees) oneSided.push_back(i);
            }
            if (oneSided.size() == 1) return acceptAt(oneSided[0], SelectionStatus::Remapped);
            if (oneSided.size() > 1) return ambiguous(std::move(oneSided));
        }

        // The occurrence is gone. Keep the former logical position but never substitute another
        // occurrence, even one with identical text, and clear any drawn highlight.
        removed_ = true;
        highlight_ = false;
        result.status = SelectionStatus::Removed;
        result.removed = true;
        result.highlightCleared = true;
        result.ordinal = ordinal_;
        result.key = key_;
        result.message = L"selected occurrence removed; highlight cleared";
        if (const Block* block = blockFor(target.block)) {
            const Hit former{target.block, 0, target.begin, target.end};
            result.excerpts.push_back(selectionExcerpt(*block, former));
        }
        return result;
    }
};

}  // namespace vf
