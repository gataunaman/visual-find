#pragma once
// Pure deterministic models for result actions (PLANS.md feature 33): Copy Match, Copy Line and
// Copy Context built from original source spans, OCR variant spelling handling, and a distinct
// focus-control action that revalidates control identity before moving keyboard focus.
// Ordinary Enter is mapped only to navigation. No clipboard or Win32 input objects live here.
#include "document.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Copy actions over original source spans
// ---------------------------------------------------------------------------------------------

enum class CopyAction { CopyMatch, CopyLine, CopyContext };

inline std::wstring copyActionLabel(CopyAction action, bool corrected) {
    switch (action) {
    case CopyAction::CopyMatch: return corrected ? L"Copy Corrected Match" : L"Copy Match";
    case CopyAction::CopyLine: return L"Copy Line";
    case CopyAction::CopyContext: return L"Copy Context";
    }
    return L"Copy";
}

// One selected occurrence. `hit` is a normalized span in the block's recognized/source text;
// `query` is the normalized query used to expand a hit that crosses joinable reading edges.
// `fuzzy` marks an OCR-variant match; `corrected` is the query-side spelling when the
// recognized text differs (for example recognized "cornputer" matched against "computer").
struct OccurrenceSource {
    Id pane{};
    Id provider{};
    Id segment{};
    Hit hit{};
    std::wstring query;
    bool ocr{};
    bool fuzzy{};
    std::wstring corrected;
    bool operator==(const OccurrenceSource&) const = default;
};

struct CopyResult {
    bool ok{};
    CopyAction action{CopyAction::CopyMatch};
    bool corrected{};           // true when this copy used the corrected spelling
    bool fuzzy{};
    std::wstring text;          // clipboard payload for the chosen source
    std::wstring recognized;    // recognized/original spelling kept available
    std::wstring label;         // distinct action label; corrected copies labelled separately
    std::wstring message;
};

namespace actions_detail {

inline const Block* findBlock(const DocumentIndex& document, Id id) {
    return document.block(id);
}

inline std::wstring joinPieces(const DocumentIndex& document,
                               const std::vector<DocumentIndex::HitPiece>& pieces) {
    std::wstring result;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        const Block* block = document.block(pieces[i].hit.block);
        if (!block) return {};
        const std::wstring part = sourceText(*block, pieces[i].begin, pieces[i].end);
        if (part.empty()) return {};
        if (i > 0) {
            bool hyphenated = false;
            const Id before = pieces[i - 1].hit.block;
            const Id after = pieces[i].hit.block;
            for (const ReadingJoin& join : document.joins()) {
                if (join.before == before && join.after == after &&
                    join.kind == ReadingJoinKind::Hyphenated &&
                    !result.empty() && result.back() == L'-') {
                    hyphenated = true;
                    break;
                }
            }
            if (!hyphenated) result += L' ';
        }
        result += part;
    }
    return result;
}

// Recognized/source spelling of a hit. In-block spans map directly through per-character
// source intervals; spans crossing soft-wrapped reading edges expand into logical pieces.
inline std::optional<std::wstring> recognizedText(const DocumentIndex& document,
                                                   const OccurrenceSource& source) {
    const Block* block = findBlock(document, source.hit.block);
    if (!block || source.hit.begin >= source.hit.end) return std::nullopt;
    if (source.hit.end <= block->normalized.size()) {
        const std::wstring text = sourceText(*block, source.hit.begin, source.hit.end);
        if (text.empty()) return std::nullopt;
        return text;
    }
    if (source.query.empty()) return std::nullopt;
    const auto pieces = document.pieces(source.hit, source.query);
    if (pieces.size() < 2) return std::nullopt;
    std::wstring joined = joinPieces(document, pieces);
    if (joined.empty()) return std::nullopt;
    return joined;
}

// Blocks contributing to the selected words, in logical reading order.
inline std::vector<const Block*> contributingBlocks(const DocumentIndex& document,
                                                    const OccurrenceSource& source) {
    std::vector<const Block*> result;
    const Block* block = findBlock(document, source.hit.block);
    if (!block) return result;
    if (source.hit.end <= block->normalized.size()) {
        result.push_back(block);
        return result;
    }
    if (!source.query.empty()) {
        const auto pieces = document.pieces(source.hit, source.query);
        for (const auto& piece : pieces) {
            if (const Block* pieceBlock = findBlock(document, piece.hit.block)) {
                if (std::find(result.begin(), result.end(), pieceBlock) == result.end())
                    result.push_back(pieceBlock);
            }
        }
    }
    if (result.empty()) result.push_back(block);
    return result;
}

inline std::wstring joinLines(const std::vector<const Block*>& blocks) {
    std::wstring result;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        if (i > 0) result += L'\n';
        result += blocks[i]->original;
    }
    return result;
}

}  // namespace actions_detail

// Copy Match: exact matched source text preserving original case and punctuation. For hits
// spanning several rectangles/visual lines, contributing pieces are emitted in logical order
// and soft line wrap is joined with one space (a retained end-of-line hyphen adds no space).
// OCR fuzzy copies keep the recognized spelling by default; correctedCopy=true selects the
// query-side corrected spelling and labels that copy separately while keeping recognized too.
inline CopyResult copyMatch(const DocumentIndex& document, const OccurrenceSource& source,
                            bool correctedCopy = false) {
    CopyResult result;
    result.action = CopyAction::CopyMatch;
    result.fuzzy = source.fuzzy;
    const auto recognized = actions_detail::recognizedText(document, source);
    if (!recognized) {
        result.ok = false;
        result.label = copyActionLabel(CopyAction::CopyMatch, false);
        result.message = L"selected occurrence no longer resolves to source text";
        return result;
    }
    result.recognized = *recognized;
    result.ok = true;
    if (source.fuzzy && correctedCopy && !source.corrected.empty()) {
        result.text = source.corrected;
        result.corrected = true;
        result.label = copyActionLabel(CopyAction::CopyMatch, true);
        result.message = L"copied corrected spelling; recognized spelling retained";
    } else {
        result.text = result.recognized;
        result.corrected = false;
        result.label = copyActionLabel(CopyAction::CopyMatch, false);
        result.message = source.fuzzy
            ? L"copied recognized OCR spelling; corrected copy available separately"
            : L"copied exact source spelling";
    }
    return result;
}

// Copy Line: complete original line(s) containing the occurrence, in logical order, with line
// breaks between visual lines. Case and punctuation are preserved verbatim.
inline CopyResult copyLine(const DocumentIndex& document, const OccurrenceSource& source) {
    CopyResult result;
    result.action = CopyAction::CopyLine;
    result.fuzzy = source.fuzzy;
    result.label = copyActionLabel(CopyAction::CopyLine, false);
    const auto blocks = actions_detail::contributingBlocks(document, source);
    if (blocks.empty()) {
        result.ok = false;
        result.message = L"selected line no longer resolves";
        return result;
    }
    result.text = actions_detail::joinLines(blocks);
    result.recognized = result.text;
    result.ok = true;
    result.message = L"copied complete original line(s) with line breaks";
    return result;
}

// Copy Context: `before` preceding and `after` following original lines from the same pane
// around the occurrence, joined with line breaks. Lines from other panes never bleed in.
inline CopyResult copyContext(const DocumentIndex& document, const OccurrenceSource& source,
                              std::size_t before = 1, std::size_t after = 1) {
    CopyResult result;
    result.action = CopyAction::CopyContext;
    result.fuzzy = source.fuzzy;
    result.label = copyActionLabel(CopyAction::CopyContext, false);
    const auto contributing = actions_detail::contributingBlocks(document, source);
    if (contributing.empty()) {
        result.ok = false;
        result.message = L"selected context no longer resolves";
        return result;
    }
    const Id pane = contributing.front()->pane;
    std::vector<const Block*> paneBlocks;
    for (const Block& block : document.blocks())
        if (block.pane == pane) paneBlocks.push_back(&block);
    auto positionOf = [&](const Block* block) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < paneBlocks.size(); ++i)
            if (paneBlocks[i] == block) return i;
        return std::nullopt;
    };
    std::optional<std::size_t> first, last;
    for (const Block* block : contributing) {
        const auto position = positionOf(block);
        if (!position) continue;
        if (!first || *position < *first) first = position;
        if (!last || *position > *last) last = position;
    }
    if (!first || !last) {
        result.ok = false;
        result.message = L"selected context blocks are not in this document";
        return result;
    }
    const std::size_t begin = *first > before ? *first - before : 0;
    const std::size_t end = std::min(paneBlocks.size() - 1, *last + after);
    std::vector<const Block*> window;
    for (std::size_t i = begin; i <= end; ++i) window.push_back(paneBlocks[i]);
    result.text = actions_detail::joinLines(window);
    result.recognized = result.text;
    result.ok = true;
    result.message = L"copied original context lines with line breaks";
    return result;
}

// ---------------------------------------------------------------------------------------------
// Ordinary Enter stays navigation; focus is a distinct, revalidated action
// ---------------------------------------------------------------------------------------------

enum class ResultKey { Enter, FocusControlCommand };
enum class ResultCommand { Navigate, FocusControl };

// Ordinary Enter maps only to navigation. Focus control is a distinct explicit command.
inline ResultCommand resultCommandFor(ResultKey key) {
    return key == ResultKey::FocusControlCommand ? ResultCommand::FocusControl
                                                 : ResultCommand::Navigate;
}

inline std::wstring resultCommandLabel(ResultCommand command) {
    return command == ResultCommand::FocusControl ? L"Focus Control" : L"Navigate";
}

// Full identity remembered for a supported control. A live control must match every field
// (including provider, window/pane instance, document, element and revision) before focus moves.
struct ControlIdentity {
    Id provider{};
    Id window{};
    Id pane{};
    Id element{};
    Id document{};
    Id revision{};
    bool valid() const { return provider != 0 && window != 0 && pane != 0 && element != 0; }
    bool operator==(const ControlIdentity&) const = default;
};

struct LiveControl {
    ControlIdentity identity;
    bool focusable{true};
    bool enabled{true};
    bool supported{true};
    Box bounds{};
};

struct FocusState {
    Id hostWindow{};
    Id hostPane{};
    Id focusedElement{};
    Id focusedDocument{};
    Id focusedRevision{};
    bool hasFocus() const { return focusedElement != 0; }
    void focus(const ControlIdentity& identity) {
        hostWindow = identity.window;
        hostPane = identity.pane;
        focusedElement = identity.element;
        focusedDocument = identity.document;
        focusedRevision = identity.revision;
    }
    bool isFocused(const ControlIdentity& identity) const {
        return focusedElement == identity.element && hostWindow == identity.window &&
               focusedRevision == identity.revision;
    }
};

enum class FocusOutcomeStatus {
    Focused,
    Unsupported,
    StaleIdentity,
    NotFound,
    Ambiguous,
    NotFocusable,
};

struct FocusOutcome {
    FocusOutcomeStatus status{FocusOutcomeStatus::NotFound};
    bool focusMoved{};
    Id element{};
    std::wstring message;
};

// Revalidates the remembered control identity against current live controls before moving
// keyboard focus. Identity mismatch (replaced window/control/document/revision), ambiguity,
// unsupported or non-focusable controls all leave the current focus untouched.
inline FocusOutcome focusControl(const ControlIdentity& expected, bool supported,
                                 const std::vector<LiveControl>& live, FocusState& state) {
    FocusOutcome outcome;
    outcome.element = expected.element;
    if (!supported) {
        outcome.status = FocusOutcomeStatus::Unsupported;
        outcome.message = L"control does not support focus action";
        return outcome;
    }
    if (!expected.valid()) {
        outcome.status = FocusOutcomeStatus::StaleIdentity;
        outcome.message = L"control identity cannot be revalidated";
        return outcome;
    }
    std::vector<const LiveControl*> matches;
    bool sameElementStale = false;
    for (const LiveControl& candidate : live) {
        if (candidate.identity == expected) {
            matches.push_back(&candidate);
        } else if (candidate.identity.provider == expected.provider &&
                   candidate.identity.element == expected.element) {
            sameElementStale = true;
        }
    }
    if (matches.empty()) {
        outcome.status = sameElementStale ? FocusOutcomeStatus::StaleIdentity
                                          : FocusOutcomeStatus::NotFound;
        outcome.message = sameElementStale
            ? L"control identity changed (window/pane/document/revision); focus not moved"
            : L"control no longer exists; focus not moved";
        return outcome;
    }
    if (matches.size() > 1) {
        outcome.status = FocusOutcomeStatus::Ambiguous;
        outcome.message = L"multiple controls share the identity; focus not moved";
        return outcome;
    }
    const LiveControl& control = *matches.front();
    if (!control.supported || !control.focusable || !control.enabled) {
        outcome.status = control.supported ? FocusOutcomeStatus::NotFocusable
                                           : FocusOutcomeStatus::Unsupported;
        outcome.message = L"control is not focusable/enabled; focus not moved";
        return outcome;
    }
    state.focus(expected);
    outcome.status = FocusOutcomeStatus::Focused;
    outcome.focusMoved = true;
    outcome.message = L"control identity revalidated; keyboard focus moved";
    return outcome;
}

}  // namespace vf
