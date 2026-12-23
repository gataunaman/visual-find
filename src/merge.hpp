#pragma once
#include "document.hpp"
#include "search.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// One pane's OCR result for the current frame. `segment` and `anchor` identify the visual sample;
// they are stored in the synthesised VisualRef locator. `words` must contain every recognized word
// in the pane, not only query matches, so line membership and neighboring words are available.
struct VisualSource {
    Id pane{};
    Id segment{};
    Id anchor{};
    std::vector<Word> words;
};

// One occurrence reported by a structured provider for the query. `text` is the exact provider
// spelling. `context` is the normalized text of the containing block (as in Block::normalized),
// and [begin, end) is the normalized match span inside it. `regions` are the provider's current
// screen rectangles for the occurrence; they may be empty when geometry is unavailable.
struct StructuredOccurrence {
    Id pane{};
    Id block{};
    Id revision{};
    std::uint32_t begin{}, end{};
    std::wstring text;
    std::wstring context;
    std::vector<Box> regions;
    std::vector<Locator> locators;
};

// One merged or unmerged query occurrence. `text` keeps the exact provider spelling when a
// structured provider contributed, otherwise the OCR spelling. `normalized` is always the
// normalized match text used for searching. `locators` holds provider locators followed by the
// visual OCR locator(s).
struct Occurrence {
    Id pane{};
    std::wstring text;
    std::wstring normalized;
    Box bounds;
    std::vector<Box> regions;
    std::vector<Locator> locators;
    bool fromVisual{};
    bool fromStructured{};
    std::optional<Hit> hit;
};

// Exact provider spelling for a normalized span in a block, mapped through originalOffsets.
// Returns nullopt when the block's offset map or span is inconsistent.
inline std::optional<std::wstring> blockSpanText(const Block& block, std::uint32_t begin,
                                                 std::uint32_t end) {
    if (block.originalOffsets.size() != block.normalized.size() + 1) return std::nullopt;
    if (begin > end || end > block.normalized.size()) return std::nullopt;
    const auto first = block.originalOffsets[begin];
    const auto last = block.originalOffsets[end];
    if (first > last || last > block.original.size()) return std::nullopt;
    return block.original.substr(first, last - first);
}

// Adapts one document hit and its current drawing rectangles into a structured occurrence. The
// block supplies pane, normalized context, exact provider spelling and locators; geometry stays
// outside the document model so the caller can supply verified rectangles from a frame.
inline StructuredOccurrence structuredOccurrence(const Block& block, const Hit& hit,
                                                 std::vector<Box> regions) {
    StructuredOccurrence result;
    result.pane = block.pane;
    result.block = hit.block;
    result.revision = hit.revision;
    result.begin = hit.begin;
    result.end = hit.end;
    result.context = block.normalized;
    if (const auto text = blockSpanText(block, hit.begin, hit.end)) result.text = *text;
    result.regions = std::move(regions);
    result.locators = block.locations;
    return result;
}

// Convenience constructor for an atomic structured label (for example a named control) whose
// entire text is the query occurrence.
inline StructuredOccurrence labelOccurrence(Id pane, Id block, Id revision, std::wstring text,
                                            std::vector<Box> regions,
                                            std::vector<Locator> locators = {}) {
    StructuredOccurrence result;
    result.pane = pane;
    result.block = block;
    result.revision = revision;
    result.context = normalize(text);
    result.begin = 0;
    result.end = static_cast<std::uint32_t>(result.context.size());
    result.text = std::move(text);
    result.regions = std::move(regions);
    result.locators = std::move(locators);
    return result;
}

namespace merge_detail {

inline bool validBox(const Box& box) { return box.width > 0 && box.height > 0; }

inline double area(const Box& box) { return validBox(box) ? box.width * box.height : 0.0; }

inline Box boundsOf(const std::vector<Box>& regions) {
    Box result{};
    bool first = true;
    for (const auto& region : regions) {
        if (!validBox(region)) continue;
        if (first) { result = region; first = false; }
        else result = unite(result, region);
    }
    return result;
}

inline double intersectionArea(const Box& a, const Box& b) {
    const double left = std::max(a.x, b.x);
    const double top = std::max(a.y, b.y);
    const double right = std::min(a.x + a.width, b.x + b.width);
    const double bottom = std::min(a.y + a.height, b.y + b.height);
    if (right <= left || bottom <= top) return 0.0;
    return (right - left) * (bottom - top);
}

inline bool containsBox(const Box& outer, const Box& inner) {
    constexpr double epsilon = 1e-6;
    return inner.x >= outer.x - epsilon && inner.y >= outer.y - epsilon &&
           inner.x + inner.width <= outer.x + outer.width + epsilon &&
           inner.y + inner.height <= outer.y + outer.height + epsilon;
}

// Immediate normalized word before a match in normalized context. Empty when the match starts a
// word; a substring inside a larger word has no separate neighbor.
inline std::wstring leftNeighbor(const std::wstring& context, std::size_t begin) {
    if (begin == 0 || begin > context.size()) return {};
    if (context[begin - 1] != L' ') return {};
    std::size_t start = begin - 1;
    while (start > 0 && context[start - 1] != L' ') --start;
    return context.substr(start, begin - 1 - start);
}

// Immediate normalized word after a match in normalized context.
inline std::wstring rightNeighbor(const std::wstring& context, std::size_t end) {
    if (end >= context.size()) return {};
    if (context[end] != L' ') return {};
    std::size_t start = end + 1;
    std::size_t finish = start;
    while (finish < context.size() && context[finish] != L' ') ++finish;
    return context.substr(start, finish - start);
}

inline VisualRef visualRef(Id segment, Id anchor, const Box& box) {
    return VisualRef{segment, anchor,
                     static_cast<std::int64_t>(std::llround(box.x)),
                     static_cast<std::int64_t>(std::llround(box.y)),
                     static_cast<int>(std::llround(box.width)),
                     static_cast<int>(std::llround(box.height))};
}

inline bool locatorLess(const Locator& a, const Locator& b) {
    if (a.index() != b.index()) return a.index() < b.index();
    if (const auto* ar = std::get_if<RangeRef>(&a)) {
        const auto* br = std::get_if<RangeRef>(&b);
        if (ar->provider != br->provider) return ar->provider < br->provider;
        if (ar->range != br->range) return ar->range < br->range;
        return ar->revision < br->revision;
    }
    if (const auto* ac = std::get_if<ControlRef>(&a)) {
        const auto* bc = std::get_if<ControlRef>(&b);
        if (ac->provider != bc->provider) return ac->provider < bc->provider;
        if (ac->element != bc->element) return ac->element < bc->element;
        return ac->revision < bc->revision;
    }
    const auto* av = std::get_if<VisualRef>(&a);
    const auto* bv = std::get_if<VisualRef>(&b);
    if (av->segment != bv->segment) return av->segment < bv->segment;
    if (av->anchor != bv->anchor) return av->anchor < bv->anchor;
    if (av->x != bv->x) return av->x < bv->x;
    if (av->y != bv->y) return av->y < bv->y;
    if (av->width != bv->width) return av->width < bv->width;
    return av->height < bv->height;
}

inline bool regionLess(const Box& a, const Box& b) {
    if (a.y != b.y) return a.y < b.y;
    if (a.x != b.x) return a.x < b.x;
    if (a.width != b.width) return a.width < b.width;
    return a.height < b.height;
}

inline bool occurrenceLess(const Occurrence& a, const Occurrence& b) {
    if (a.pane != b.pane) return a.pane < b.pane;
    if (a.bounds.y != b.bounds.y) return a.bounds.y < b.bounds.y;
    if (a.bounds.x != b.bounds.x) return a.bounds.x < b.bounds.x;
    if (a.bounds.width != b.bounds.width) return a.bounds.width < b.bounds.width;
    if (a.bounds.height != b.bounds.height) return a.bounds.height < b.bounds.height;
    if (a.normalized != b.normalized) return a.normalized < b.normalized;
    if (a.text != b.text) return a.text < b.text;
    if (a.regions.size() != b.regions.size()) return a.regions.size() < b.regions.size();
    for (std::size_t i = 0; i < std::min(a.regions.size(), b.regions.size()); ++i) {
        if (a.regions[i] == b.regions[i]) continue;
        return regionLess(a.regions[i], b.regions[i]);
    }
    if (a.fromVisual != b.fromVisual) return a.fromVisual < b.fromVisual;
    if (a.fromStructured != b.fromStructured) return a.fromStructured < b.fromStructured;
    if (a.locators.size() != b.locators.size()) return a.locators.size() < b.locators.size();
    for (std::size_t i = 0; i < std::min(a.locators.size(), b.locators.size()); ++i) {
        if (a.locators[i].index() != b.locators[i].index() || locatorLess(a.locators[i], b.locators[i]))
            return locatorLess(a.locators[i], b.locators[i]);
        if (locatorLess(b.locators[i], a.locators[i])) return false;
    }
    if (a.hit.has_value() != b.hit.has_value()) return !a.hit.has_value();
    if (a.hit && b.hit) {
        if (a.hit->block != b.hit->block) return a.hit->block < b.hit->block;
        if (a.hit->revision != b.hit->revision) return a.hit->revision < b.hit->revision;
        if (a.hit->begin != b.hit->begin) return a.hit->begin < b.hit->begin;
        if (a.hit->end != b.hit->end) return a.hit->end < b.hit->end;
    }
    return false;
}

struct VisualCandidate {
    Occurrence occurrence;
    std::wstring lineText;
    std::wstring left;
    std::wstring right;
};

struct StructuredCandidate {
    Occurrence occurrence;
    std::wstring match;
    std::wstring context;
    std::wstring left;
    std::wstring right;
};

}  // namespace merge_detail

// Merges one query's visible OCR occurrences with structured document occurrences.
//
// Candidates must share a pane, overlap geometrically and carry the same normalized match text.
// They are resolved with line-text membership and immediate neighboring words, then one-to-one in
// deterministic best-score order. A merged occurrence keeps the provider spelling and provider
// geometry when available, and carries provider locators followed by the visual OCR locator(s).
// Unmatched visual and structured occurrences are kept. A structured parent label that merely
// repeats a contained structured occurrence's text and context is treated as a duplicate container
// rather than an extra occurrence; it never suppresses OCR words inside its rectangle.
inline std::vector<Occurrence> mergeOccurrences(const std::wstring& query,
                                                const std::vector<VisualSource>& visualSources,
                                                const std::vector<StructuredOccurrence>& structured) {
    const std::wstring queryNorm = normalize(query);
    if (queryNorm.empty()) return {};

    // --- visible OCR occurrences, derived from SearchIndex spans before geometry ---
    std::vector<merge_detail::VisualCandidate> visuals;
    for (const auto& source : visualSources) {
        std::vector<std::wstring> normalizedWords(source.words.size());
        struct Slot { std::size_t word{}, begin{}, end{}; };
        std::vector<Slot> slots;
        std::wstring joined;
        for (std::size_t i = 0; i < source.words.size(); ++i) {
            normalizedWords[i] = normalize(source.words[i].text);
            if (normalizedWords[i].empty()) continue;
            if (!joined.empty()) joined += L' ';
            const std::size_t begin = joined.size();
            joined += normalizedWords[i];
            slots.push_back({i, begin, joined.size()});
        }
        if (slots.empty()) continue;

        // Precompute each OCR line in left-to-right order for line membership and neighbors.
        std::map<unsigned, std::vector<std::size_t>> lines;
        for (std::size_t i = 0; i < source.words.size(); ++i) {
            if (!normalizedWords[i].empty()) lines[source.words[i].line].push_back(i);
        }
        for (auto& [line, ids] : lines) {
            std::stable_sort(ids.begin(), ids.end(), [&](std::size_t a, std::size_t b) {
                if (source.words[a].bounds.x != source.words[b].bounds.x)
                    return source.words[a].bounds.x < source.words[b].bounds.x;
                return a < b;
            });
        }
        auto lineText = [&](unsigned line) {
            std::wstring text;
            const auto found = lines.find(line);
            if (found == lines.end()) return text;
            for (std::size_t id : found->second) {
                if (!text.empty()) text += L' ';
                text += normalizedWords[id];
            }
            return text;
        };

        SearchIndex index(source.words);
        const auto spans = index.findSpans(query);
        const std::wstring& searchText = index.text();
        for (const auto& span : spans) {
            auto first = std::lower_bound(slots.begin(), slots.end(), span.begin,
                [](const Slot& slot, std::size_t offset) { return slot.end <= offset; });
            std::vector<std::size_t> contributing;
            for (auto it = first; it != slots.end() && it->begin < span.end; ++it)
                contributing.push_back(it->word);
            if (contributing.empty()) continue;

            const auto geometry = index.geometry(span);
            if (geometry.regions.empty()) continue;

            std::wstring spelling;
            for (std::size_t id : contributing) {
                if (!spelling.empty()) spelling += L' ';
                spelling += source.words[id].text;
            }

            merge_detail::VisualCandidate candidate;
            candidate.occurrence.pane = source.pane;
            candidate.occurrence.text = std::move(spelling);
            candidate.occurrence.normalized =
                searchText.substr(span.begin, span.end - span.begin);
            candidate.occurrence.bounds = geometry.bounds;
            candidate.occurrence.regions = geometry.regions;
            candidate.occurrence.fromVisual = true;
            for (const auto& region : geometry.regions)
                candidate.occurrence.locators.push_back(
                    merge_detail::visualRef(source.segment, source.anchor, region));

            const std::size_t firstWord = contributing.front();
            const std::size_t lastWord = contributing.back();
            const unsigned firstLine = source.words[firstWord].line;
            const unsigned lastLine = source.words[lastWord].line;

            const auto onLine = [&](unsigned line, std::size_t word, bool before) -> std::wstring {
                const auto found = lines.find(line);
                if (found == lines.end()) return {};
                const auto& ids = found->second;
                const auto it = std::find(ids.begin(), ids.end(), word);
                if (it == ids.end()) return {};
                if (before) {
                    if (it == ids.begin()) return {};
                    return normalizedWords[*std::prev(it)];
                }
                const auto next = std::next(it);
                if (next == ids.end()) return {};
                return normalizedWords[*next];
            };
            candidate.left = onLine(firstLine, firstWord, true);
            candidate.right = onLine(lastLine, lastWord, false);

            std::vector<unsigned> usedLines;
            for (std::size_t id : contributing) {
                const unsigned line = source.words[id].line;
                if (std::find(usedLines.begin(), usedLines.end(), line) == usedLines.end())
                    usedLines.push_back(line);
            }
            for (unsigned line : usedLines) {
                const auto text = lineText(line);
                if (text.empty()) continue;
                if (!candidate.lineText.empty()) candidate.lineText += L' ';
                candidate.lineText += text;
            }
            visuals.push_back(std::move(candidate));
        }
    }

    // --- structured occurrences, normalized text kept apart from provider spelling ---
    std::vector<merge_detail::StructuredCandidate> structures;
    for (const auto& source : structured) {
        std::wstring context = source.context;
        std::uint32_t begin = source.begin;
        std::uint32_t end = source.end;
        if (context.empty() && !source.text.empty()) {
            context = normalize(source.text);
            begin = 0;
            end = static_cast<std::uint32_t>(context.size());
        }
        std::wstring match;
        if (end > begin && end <= context.size()) match = context.substr(begin, end - begin);
        if (match.empty()) match = normalize(source.text);
        if (match != queryNorm) continue;
        if (end <= begin || end > context.size() || context.substr(begin, end - begin) != match) {
            const auto normalizedText = normalize(source.text);
            const std::size_t at = context.find(normalizedText);
            if (at != std::wstring::npos) {
                begin = static_cast<std::uint32_t>(at);
                end = static_cast<std::uint32_t>(at + normalizedText.size());
            } else {
                begin = 0;
                end = static_cast<std::uint32_t>(context.size());
            }
        }

        merge_detail::StructuredCandidate candidate;
        candidate.occurrence.pane = source.pane;
        candidate.occurrence.text = source.text.empty() ? match : source.text;
        candidate.occurrence.normalized = match;
        candidate.occurrence.bounds = merge_detail::boundsOf(source.regions);
        candidate.occurrence.regions = source.regions;
        candidate.occurrence.locators = source.locators;
        candidate.occurrence.fromStructured = true;
        candidate.occurrence.hit = Hit{source.block, source.revision, begin, end};
        candidate.match = match;
        candidate.context = context;
        candidate.left = merge_detail::leftNeighbor(context, begin);
        candidate.right = merge_detail::rightNeighbor(context, end);
        structures.push_back(std::move(candidate));
    }

    // --- resolve duplicate parent labels: same pane/text/context inside a larger rectangle ---
    std::vector<bool> redundantParent(structures.size(), false);
    for (std::size_t i = 0; i < structures.size(); ++i) {
        const auto& parent = structures[i];
        const double parentArea = merge_detail::area(parent.occurrence.bounds);
        if (parentArea <= 0) continue;
        for (std::size_t j = 0; j < structures.size(); ++j) {
            if (i == j) continue;
            const auto& child = structures[j];
            if (child.occurrence.pane != parent.occurrence.pane) continue;
            if (child.context != parent.context || child.match != parent.match) continue;
            const double childArea = merge_detail::area(child.occurrence.bounds);
            if (childArea <= 0 || childArea >= parentArea * 0.75) continue;
            if (!merge_detail::containsBox(parent.occurrence.bounds, child.occurrence.bounds))
                continue;
            redundantParent[i] = true;
            break;
        }
    }

    // --- candidate pairs: same pane, overlapping geometry, compatible normalized text ---
    struct Pair {
        std::size_t visual{};
        std::size_t structured{};
        double score{}, coverage{}, precision{};
    };
    std::vector<Pair> pairs;
    for (std::size_t v = 0; v < visuals.size(); ++v) {
        const auto& visual = visuals[v];
        const double visualArea = merge_detail::area(visual.occurrence.bounds);
        if (visualArea <= 0) continue;
        for (std::size_t s = 0; s < structures.size(); ++s) {
            if (redundantParent[s]) continue;
            const auto& structure = structures[s];
            if (visual.occurrence.pane != structure.occurrence.pane) continue;
            if (visual.occurrence.normalized != structure.match) continue;
            const double structuredArea = merge_detail::area(structure.occurrence.bounds);
            if (structuredArea <= 0) continue;
            const double overlap = merge_detail::intersectionArea(visual.occurrence.bounds,
                                                                  structure.occurrence.bounds);
            if (overlap <= 0) continue;
            const double coverage = overlap / std::min(visualArea, structuredArea);
            const double precision = overlap / structuredArea;
            double score = 2.0 * coverage + 0.5 * precision;
            if (visual.lineText == structure.context) score += 4.0;
            if (visual.left == structure.left) score += 2.0;
            if (visual.right == structure.right) score += 2.0;
            pairs.push_back({v, s, score, coverage, precision});
        }
    }
    std::sort(pairs.begin(), pairs.end(), [&](const Pair& a, const Pair& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.coverage != b.coverage) return a.coverage > b.coverage;
        if (a.precision != b.precision) return a.precision > b.precision;
        const auto& av = visuals[a.visual].occurrence.bounds;
        const auto& bv = visuals[b.visual].occurrence.bounds;
        if (av.y != bv.y) return av.y < bv.y;
        if (av.x != bv.x) return av.x < bv.x;
        if (av.width != bv.width) return av.width < bv.width;
        if (av.height != bv.height) return av.height < bv.height;
        const auto& as = structures[a.structured].occurrence.bounds;
        const auto& bs = structures[b.structured].occurrence.bounds;
        if (as.y != bs.y) return as.y < bs.y;
        if (as.x != bs.x) return as.x < bs.x;
        if (as.width != bs.width) return as.width < bs.width;
        if (as.height != bs.height) return as.height < bs.height;
        if (a.visual != b.visual) return a.visual < b.visual;
        return a.structured < b.structured;
    });

    std::vector<std::optional<std::size_t>> visualMatch(visuals.size());
    std::vector<bool> structuredUsed(structures.size(), false);
    for (const auto& pair : pairs) {
        if (visualMatch[pair.visual] || structuredUsed[pair.structured]) continue;
        visualMatch[pair.visual] = pair.structured;
        structuredUsed[pair.structured] = true;
    }

    // --- emit one occurrence per physical match plus every unmatched occurrence ---
    std::vector<Occurrence> results;
    results.reserve(visuals.size() + structures.size());
    for (std::size_t v = 0; v < visuals.size(); ++v) {
        if (!visualMatch[v]) {
            results.push_back(visuals[v].occurrence);
            continue;
        }
        const auto& visual = visuals[v].occurrence;
        const auto& structure = structures[*visualMatch[v]].occurrence;
        Occurrence merged;
        merged.pane = visual.pane;
        merged.text = structure.text.empty() ? visual.text : structure.text;
        merged.normalized = visual.normalized;
        const Box structuredBounds = merge_detail::boundsOf(structure.regions);
        if (!structure.regions.empty() && merge_detail::validBox(structuredBounds)) {
            merged.bounds = structuredBounds;
            merged.regions = structure.regions;
        } else {
            merged.bounds = visual.bounds;
            merged.regions = visual.regions;
        }
        merged.locators = structure.locators;
        merged.locators.insert(merged.locators.end(), visual.locators.begin(), visual.locators.end());
        merged.fromVisual = true;
        merged.fromStructured = true;
        merged.hit = structure.hit;
        results.push_back(std::move(merged));
    }
    for (std::size_t s = 0; s < structures.size(); ++s) {
        if (redundantParent[s] || structuredUsed[s]) continue;
        results.push_back(structures[s].occurrence);
    }
    std::sort(results.begin(), results.end(), merge_detail::occurrenceLess);
    return results;
}

}  // namespace vf
