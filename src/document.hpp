#pragma once
#include "search.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace vf {

using Id = std::uint64_t;

// Where an occurrence lives inside its provider. A range can be searchable long before it has a
// drawable rectangle; a control identifies a real element; a visual locator is a pixel position.
struct RangeRef   { Id provider{}, range{}, revision{}; };
struct ControlRef { Id provider{}, element{}, revision{}; };
struct VisualRef  { Id segment{}, anchor{}; std::int64_t x{}, y{}; int width{}, height{}; };
using Locator = std::variant<RangeRef, ControlRef, VisualRef>;

// Half-open span of UTF-16 source characters in Block::original.
struct SourceSpan {
    std::uint32_t begin{}, end{};
    bool empty() const { return end <= begin; }
    bool operator==(const SourceSpan&) const = default;
};

// One searchable text unit in reading order. `original` keeps the provider spelling; `normalized`
// is the whitespace/Unicode-folded text that searches and hit spans use. `originalOffsets` has
// normalized.size() + 1 entries mapping each normalized boundary back to the original text.
// `sourceSpans` carries one source interval per normalized character so expanded characters
// (ligatures) and combined characters (base + combining mark, collapsed whitespace runs) still
// map back to a complete, non-empty source interval.
struct Block {
    Id id{}, pane{}, revision{};
    std::wstring original, normalized;
    std::vector<std::uint32_t> originalOffsets;
    std::vector<SourceSpan> sourceSpans;
    std::vector<Locator> locations;
};

// Half-open span [begin, end) in the block's normalized text.
struct Hit {
    Id block{}, revision{};
    std::uint32_t begin{}, end{};
    bool operator==(const Hit&) const = default;
};

// A hit that has been verified against a specific frame with its current drawing rectangles.
struct DrawHit {
    Hit hit;
    Id frame{};
    std::vector<Box> regions;
};

// Adjacency between consecutive blocks in reading order. Only a soft wrap / contiguous chunk
// boundary (or an explicitly confirmed hyphenated wrap) lets a phrase cross the boundary. Plain
// rows, cells and separate islands stay hard boundaries unless connected by such an edge.
enum class ReadingJoinKind { Hard, SoftWrap, Contiguous, Hyphenated };
struct ReadingJoin {
    Id before{}, after{};
    ReadingJoinKind kind{ReadingJoinKind::Hard};
    bool joinable() const {
        return kind == ReadingJoinKind::SoftWrap || kind == ReadingJoinKind::Contiguous ||
               kind == ReadingJoinKind::Hyphenated;
    }
    bool operator==(const ReadingJoin&) const = default;
};

// One observed island of contiguous content inside a pane. A scrollbar drag across many pages
// creates separate islands; they stay disconnected until overlap or trustworthy document
// positions confirm adjacency and the caller supplies ReadingJoin edges.
struct DocumentSegment {
    Id id{}, pane{};
    std::vector<Id> blocks;
    std::int64_t documentBegin{}, documentEnd{};
    bool positionsKnown{};
    bool operator==(const DocumentSegment&) const = default;
};

namespace document_detail {
inline bool combiningMark(wchar_t character) {
    WORD type{};
    return GetStringTypeW(CT_CTYPE3, &character, 1, &type) && (type & C3_NONSPACING) != 0;
}
inline bool highSurrogate(wchar_t character) { return character >= 0xD800 && character <= 0xDBFF; }
inline bool lowSurrogate(wchar_t character) { return character >= 0xDC00 && character <= 0xDFFF; }

// Normalizes one already-whitespace-free source unit and returns its source interval per output
// UTF-16 character. NFKC expansions and base+combining-mark compositions all share the unit span.
inline std::wstring normalizeUnit(const std::wstring& unit, std::vector<SourceSpan>& spans,
                                  std::uint32_t begin, std::uint32_t end) {
    const std::wstring value = normalize(unit);
    for (std::size_t i = 0; i < value.size(); ++i) spans.push_back({begin, end});
    return value;
}

inline void buildNormalization(const std::wstring& original, std::wstring& normalized,
                               std::vector<SourceSpan>& spans,
                               std::vector<std::uint32_t>& offsets) {
    normalized.clear();
    spans.clear();
    offsets.clear();
    std::wstring result;
    std::vector<SourceSpan> mapped;
    std::optional<SourceSpan> pendingSpace;
    std::size_t i = 0;
    while (i < original.size()) {
        if (whitespace(original[i])) {
            const std::size_t start = i;
            while (i < original.size() && whitespace(original[i])) ++i;
            pendingSpace = SourceSpan{static_cast<std::uint32_t>(start),
                                      static_cast<std::uint32_t>(i)};
            continue;
        }
        if (pendingSpace && !result.empty()) {
            result += L' ';
            mapped.push_back(*pendingSpace);
        }
        pendingSpace.reset();
        const std::size_t start = i;
        if (highSurrogate(original[i]) && i + 1 < original.size() &&
            lowSurrogate(original[i + 1])) i += 2;
        else ++i;
        while (i < original.size() && combiningMark(original[i])) ++i;
        const std::wstring unit = original.substr(start, i - start);
        result += normalizeUnit(unit, mapped, static_cast<std::uint32_t>(start),
                                static_cast<std::uint32_t>(i));
    }
    const std::wstring target = normalize(original);
    if (result == target) {
        normalized = std::move(result);
        spans = std::move(mapped);
    } else {
        // Context-sensitive normalization (for example a final-sigma change) can differ from
        // per-unit normalization. Keep the authoritative whole-string result and build a
        // monotonic source mapping from prefixes so no text is lost.
        normalized = target;
        spans.clear();
        std::size_t covered = 0;
        for (std::size_t end = 1; end <= original.size() && covered < normalized.size(); ++end) {
            const std::wstring prefix = normalize(original.substr(0, end));
            while (covered < prefix.size() && covered < normalized.size()) {
                const SourceSpan span{static_cast<std::uint32_t>(end - 1),
                                      static_cast<std::uint32_t>(end)};
                spans.push_back(span);
                ++covered;
            }
        }
        while (spans.size() < normalized.size())
            spans.push_back({static_cast<std::uint32_t>(original.size()),
                             static_cast<std::uint32_t>(original.size())});
    }
    // Boundary map: start is 0; each boundary after normalized char j is the end of that char's
    // source interval. Empty normalized text maps to 0.
    offsets.push_back(0);
    for (const SourceSpan& span : spans) offsets.push_back(span.end);
    if (normalized.empty()) offsets[0] = 0;
}
}  // namespace document_detail

// Maps normalized boundaries to source boundaries. Kept for callers that only need boundary
// offsets; sourceSpanFor() is preferred for expanded/combined characters.
inline std::vector<std::uint32_t> normalizedOffsets(const std::wstring& original,
                                                    const std::wstring& normalized) {
    std::wstring built;
    std::vector<SourceSpan> spans;
    std::vector<std::uint32_t> map;
    document_detail::buildNormalization(original, built, spans, map);
    if (built == normalized) return map;
    std::vector<std::uint32_t> fallback(normalized.size() + 1,
                                        static_cast<std::uint32_t>(original.size()));
    fallback[0] = 0;
    std::size_t covered = 0;
    for (std::size_t i = 1; i <= original.size() && covered < normalized.size(); ++i) {
        const std::wstring prefix = normalize(original.substr(0, i));
        while (covered < prefix.size() && covered < normalized.size())
            fallback[++covered] = static_cast<std::uint32_t>(i);
    }
    return fallback;
}

// Normalizes the original text once and builds the source-boundary map for it.
inline Block makeBlock(Id id, Id pane, Id revision, std::wstring original,
                       std::vector<Locator> locations = {}) {
    Block block;
    block.id = id; block.pane = pane; block.revision = revision;
    block.original = std::move(original);
    document_detail::buildNormalization(block.original, block.normalized, block.sourceSpans,
                                        block.originalOffsets);
    block.locations = std::move(locations);
    return block;
}

// Complete source interval covering normalized [begin, end). Handles an occurrence that starts
// or ends inside an NFKC expansion or a base+combining-mark composition.
inline std::optional<SourceSpan> sourceSpanFor(const Block& block, std::uint32_t begin,
                                               std::uint32_t end) {
    if (begin >= end || end > block.normalized.size()) return std::nullopt;
    if (block.sourceSpans.size() == block.normalized.size()) {
        const auto& first = block.sourceSpans[begin];
        const auto& last = block.sourceSpans[end - 1];
        if (first.end > first.begin && last.end > last.begin && first.begin <= last.end)
            return SourceSpan{first.begin, last.end};
    }
    if (block.originalOffsets.size() != block.normalized.size() + 1) return std::nullopt;
    const auto first = block.originalOffsets[begin];
    const auto last = block.originalOffsets[end];
    if (first > last || last > block.original.size()) return std::nullopt;
    if (first == last) return std::nullopt;
    return SourceSpan{first, last};
}

inline std::wstring sourceText(const Block& block, std::uint32_t begin, std::uint32_t end) {
    const auto span = sourceSpanFor(block, begin, end);
    if (!span || span->begin > span->end || span->end > block.original.size()) return {};
    return block.original.substr(span->begin, span->end - span->begin);
}

// Searches a document's blocks in reading order. Occurrences stay tied to block identity and a
// normalized span; geometry is deliberately not part of this model. Explicit joinable reading
// edges allow wrapped/chunked phrases to cross adjacent blocks once, owned by the starting block;
// disconnected islands and hard boundaries never concatenate. Occurrences never cross a missing
// or ambiguous join.
class DocumentIndex {
    std::vector<Block> blocks_;
    std::vector<ReadingJoin> joins_;
    std::vector<Id> chainStart_, chainNext_;

    void buildChains() {
        chainStart_.assign(blocks_.size(), 0);
        chainNext_.assign(blocks_.size(), 0);
        std::unordered_map<Id, std::size_t> byId;
        for (std::size_t i = 0; i < blocks_.size(); ++i) {
            if (!byId.emplace(blocks_[i].id, i).second) continue;
        }
        std::vector<std::pair<std::size_t, std::size_t>> edges;
        std::unordered_map<std::size_t, std::size_t> outCount, inCount;
        for (const auto& join : joins_) {
            if (!join.joinable()) continue;
            const auto a = byId.find(join.before), b = byId.find(join.after);
            if (a == byId.end() || b == byId.end() || a->second == b->second) continue;
            if (blocks_[a->second].pane != blocks_[b->second].pane) continue;
            const auto edge = std::make_pair(a->second, b->second);
            if (std::find(edges.begin(), edges.end(), edge) != edges.end()) continue;
            edges.push_back(edge);
            ++outCount[edge.first];
            ++inCount[edge.second];
        }
        // Any ambiguous fan-in/fan-out taints the whole local adjacency: every competing edge
        // becomes a hard boundary rather than silently selecting one reading order.
        for (const auto& [parent, child] : edges) {
            if (outCount[parent] != 1 || inCount[child] != 1) continue;
            chainNext_[parent] = blocks_[child].id;
            chainStart_[child] = blocks_[parent].id;
        }
    }
    std::size_t indexOf(Id id) const {
        for (std::size_t i = 0; i < blocks_.size(); ++i) if (blocks_[i].id == id) return i;
        return blocks_.size();
    }
public:
    DocumentIndex() = default;
    explicit DocumentIndex(std::vector<Block> blocks, std::vector<ReadingJoin> joins = {})
        : blocks_(std::move(blocks)), joins_(std::move(joins)) { buildChains(); }
    const std::vector<Block>& blocks() const { return blocks_; }
    const std::vector<ReadingJoin>& joins() const { return joins_; }
    void setReadingJoins(std::vector<ReadingJoin> joins) { joins_ = std::move(joins); buildChains(); }
    void addReadingJoin(ReadingJoin join) { joins_.push_back(join); buildChains(); }
    const Block* block(Id id) const {
        const std::size_t index = indexOf(id);
        return index < blocks_.size() ? &blocks_[index] : nullptr;
    }
    // Blocks whose reading chain starts at each block id (useful to display known islands).
    Id chainStartOf(Id id) const {
        const std::size_t index = indexOf(id);
        return index < blocks_.size() ? chainStart_[index] : 0;
    }
    Id chainNextOf(Id id) const {
        const std::size_t index = indexOf(id);
        return index < blocks_.size() ? chainNext_[index] : 0;
    }

    std::vector<Hit> find(const std::wstring& query) const {
        const auto needle = normalize(query);
        std::vector<Hit> results;
        if (needle.empty()) return results;
        std::unordered_set<std::string> emitted;
        auto addUnique = [&](const Hit& hit) {
            const std::string key = std::to_string(hit.block) + ":" +
                std::to_string(hit.revision) + ":" + std::to_string(hit.begin) + ":" +
                std::to_string(hit.end);
            if (emitted.insert(key).second) results.push_back(hit);
        };
        for (const auto& block : blocks_) {
            if (block.normalized.empty()) continue;
            size_t pos = 0;
            while ((pos = block.normalized.find(needle, pos)) != std::wstring::npos) {
                addUnique(Hit{block.id, block.revision, static_cast<std::uint32_t>(pos),
                              static_cast<std::uint32_t>(pos + needle.size())});
                pos += needle.size();
            }
        }
        // Crossing occurrences over explicitly joined contiguous/wrapped chains.
        std::vector<bool> visited(blocks_.size(), false);
        for (std::size_t start = 0; start < blocks_.size(); ++start) {
            if (visited[start] || chainStart_[start] != 0) continue;
            std::vector<std::size_t> chain;
            for (std::size_t cursor = start; cursor < blocks_.size();) {
                if (visited[cursor]) break;
                visited[cursor] = true;
                chain.push_back(cursor);
                if (!chainNext_[cursor]) break;
                const std::size_t next = indexOf(chainNext_[cursor]);
                if (next >= blocks_.size()) break;
                cursor = next;
            }
            if (chain.size() < 2) continue;
            std::wstring combined;
            std::vector<std::size_t> offsets;
            offsets.reserve(chain.size());
            for (std::size_t i = 0; i < chain.size(); ++i) {
                const Block& block = blocks_[chain[i]];
                if (i > 0) {
                    const ReadingJoin* join = nullptr;
                    for (const auto& candidate : joins_) {
                        if (candidate.before == blocks_[chain[i - 1]].id &&
                            candidate.after == block.id && candidate.joinable()) {
                            join = &candidate;
                            break;
                        }
                    }
                    if (!join) break;
                    bool hyphenated = join->kind == ReadingJoinKind::Hyphenated &&
                                      !combined.empty() && combined.back() == L'-';
                    if (!hyphenated) combined += L' ';
                }
                offsets.push_back(combined.size());
                combined += block.normalized;
            }
            size_t pos = 0;
            while ((pos = combined.find(needle, pos)) != std::wstring::npos) {
                const std::size_t end = pos + needle.size();
                std::size_t first = 0, last = 0;
                for (std::size_t i = 0; i < offsets.size(); ++i) {
                    if (offsets[i] <= pos) first = i;
                    if (offsets[i] < end) last = i;
                }
                const Block& startBlock = blocks_[chain[first]];
                const Block& endBlock = blocks_[chain[last]];
                if (&startBlock != &endBlock) {
                    const std::uint32_t localBegin =
                        static_cast<std::uint32_t>(pos - offsets[first]);
                    addUnique(Hit{startBlock.id, startBlock.revision, localBegin,
                                  static_cast<std::uint32_t>(localBegin + needle.size())});
                }
                pos += needle.size();
            }
        }
        return results;
    }

    // Expands a hit into per-block local spans, including crossing hits spread over a joinable
    // reading chain. Returns an empty list when the hit no longer resolves. The query is
    // normalized and must equal the text at the hit span.
    struct HitPiece { Hit hit; std::uint32_t begin{}, end{}; };
    std::vector<HitPiece> pieces(const Hit& hit, const std::wstring& query) const {
        std::vector<HitPiece> result;
        const std::size_t start = indexOf(hit.block);
        if (start >= blocks_.size()) return result;
        const std::wstring needle = normalize(query);
        if (needle.empty()) return result;
        // Normal in-block hit.
        if (hit.end <= blocks_[start].normalized.size() && hit.begin < hit.end &&
            hit.end - hit.begin == needle.size() &&
            blocks_[start].normalized.compare(hit.begin, hit.end - hit.begin, needle) == 0) {
            result.push_back({hit, hit.begin, hit.end});
            return result;
        }
        // Rebuild the chain containing the owning block and map the crossing span.
        std::size_t chainBegin = start;
        std::unordered_set<std::size_t> seen;
        while (chainStart_[chainBegin] != 0) {
            const std::size_t parent = indexOf(chainStart_[chainBegin]);
            if (parent >= blocks_.size() || !seen.insert(parent).second) break;
            chainBegin = parent;
        }
        std::vector<std::size_t> chain;
        std::wstring combined;
        std::vector<std::size_t> offsets;
        for (std::size_t cursor = chainBegin; cursor < blocks_.size();) {
            if (!seen.insert(cursor).second && cursor != chainBegin) break;
            const std::size_t relative = chain.size();
            if (relative > 0) {
                const Id previousId = blocks_[chain.back()].id;
                const ReadingJoin* join = nullptr;
                for (const auto& candidate : joins_) {
                    if (candidate.before == previousId && candidate.after == blocks_[cursor].id &&
                        candidate.joinable()) { join = &candidate; break; }
                }
                if (!join) break;
                const bool hyphenated = join->kind == ReadingJoinKind::Hyphenated &&
                                        !combined.empty() && combined.back() == L'-';
                if (!hyphenated) combined += L' ';
            }
            chain.push_back(cursor);
            offsets.push_back(combined.size());
            combined += blocks_[cursor].normalized;
            const Id nextId = chainNext_[cursor];
            if (!nextId) break;
            cursor = indexOf(nextId);
            if (cursor >= blocks_.size()) break;
        }
        const std::size_t owner = std::find(chain.begin(), chain.end(), start) - chain.begin();
        if (owner >= chain.size()) return result;
        const std::size_t combinedStart = offsets[owner] + hit.begin;
        if (combinedStart + needle.size() > combined.size()) return result;
        if (combined.compare(combinedStart, needle.size(), needle) != 0) return result;
        const std::size_t combinedEnd = combinedStart + needle.size();
        for (std::size_t i = 0; i < chain.size(); ++i) {
            const Block& block = blocks_[chain[i]];
            const std::size_t blockBegin = offsets[i];
            const std::size_t blockEnd = blockBegin + block.normalized.size();
            const std::size_t overlapBegin = std::max(combinedStart, blockBegin);
            const std::size_t overlapEnd = std::min(combinedEnd, blockEnd);
            if (overlapEnd <= overlapBegin) continue;
            const std::uint32_t localBegin = static_cast<std::uint32_t>(overlapBegin - blockBegin);
            const std::uint32_t localEnd = static_cast<std::uint32_t>(overlapEnd - blockBegin);
            result.push_back({Hit{block.id, block.revision, localBegin, localEnd},
                              localBegin, localEnd});
        }
        return result.size() >= 2 ? result : std::vector<HitPiece>{};
    }
};

}  // namespace vf
