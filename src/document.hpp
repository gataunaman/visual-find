#pragma once
#include "search.hpp"
#include <cstdint>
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

// One searchable text unit in reading order. `original` keeps the provider spelling; `normalized`
// is the whitespace/Unicode-folded text that searches and hit spans use. `originalOffsets` has
// normalized.size() + 1 entries mapping each normalized boundary back to the original text.
struct Block {
    Id id{}, pane{}, revision{};
    std::wstring original, normalized;
    std::vector<std::uint32_t> originalOffsets;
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

// Maps normalized boundaries to source boundaries. For a prefix that expands or combines
// characters the first original prefix reaching each normalized boundary is used.
inline std::vector<std::uint32_t> normalizedOffsets(const std::wstring& original,
                                                    const std::wstring& normalized) {
    std::vector<std::uint32_t> map(normalized.size() + 1, static_cast<std::uint32_t>(original.size()));
    map[0] = 0;
    size_t covered = 0;
    for (size_t i = 1; i <= original.size() && covered < normalized.size(); ++i) {
        const std::wstring prefix = normalize(original.substr(0, i));
        while (covered < prefix.size() && covered < normalized.size())
            map[++covered] = static_cast<std::uint32_t>(i);
    }
    return map;
}

// Normalizes the original text once and builds the source-boundary map for it.
inline Block makeBlock(Id id, Id pane, Id revision, std::wstring original,
                       std::vector<Locator> locations = {}) {
    Block block;
    block.id = id; block.pane = pane; block.revision = revision;
    block.original = std::move(original);
    block.normalized = normalize(block.original);
    block.originalOffsets = normalizedOffsets(block.original, block.normalized);
    block.locations = std::move(locations);
    return block;
}

// Searches a document's blocks in reading order. Occurrences stay tied to block identity and a
// normalized span; geometry is deliberately not part of this model.
class DocumentIndex {
    std::vector<Block> blocks_;
public:
    DocumentIndex() = default;
    explicit DocumentIndex(std::vector<Block> blocks) : blocks_(std::move(blocks)) {}
    const std::vector<Block>& blocks() const { return blocks_; }
    std::vector<Hit> find(const std::wstring& query) const {
        const auto needle = normalize(query);
        std::vector<Hit> results;
        if (needle.empty()) return results;
        for (const auto& block : blocks_) {
            if (block.normalized.empty()) continue;
            size_t pos = 0;
            while ((pos = block.normalized.find(needle, pos)) != std::wstring::npos) {
                results.push_back({block.id, block.revision, static_cast<std::uint32_t>(pos),
                                   static_cast<std::uint32_t>(pos + needle.size())});
                pos += needle.size();
            }
        }
        return results;
    }
};

}  // namespace vf
