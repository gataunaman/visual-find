#pragma once
#include "document.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Normalization options and per-block normalized-text cache keying
// ---------------------------------------------------------------------------------------------

// The three stages of search.hpp's normalize(), each switchable. With every flag true the result
// is identical to normalize(). Cache entries are keyed by (block id, block revision, option key),
// so changing options recomputes normalized text from the block's original spelling without
// re-capturing or re-recognizing the block.
struct NormalizationOptions {
    bool compatibility{true};       // NFKC
    bool caseFold{true};            // invariant lowercase
    bool collapseWhitespace{true};  // trim and collapse runs to one space
    bool operator==(const NormalizationOptions&) const = default;
    std::uint64_t key() const {
        return (compatibility ? 1ULL : 0ULL) | (caseFold ? 2ULL : 0ULL) |
               (collapseWhitespace ? 4ULL : 0ULL);
    }
};

inline std::wstring normalizeWithOptions(const std::wstring& input,
                                         const NormalizationOptions& options) {
    if (input.empty()) return {};
    std::wstring text = input;
    if (options.compatibility) {
        const int size = NormalizeString(NormalizationKC, text.data(), int(text.size()), nullptr, 0);
        std::wstring normalized(size > 0 ? size : text.size(), L'\0');
        const int written = size > 0 ? NormalizeString(NormalizationKC, text.data(), int(text.size()),
                                                        normalized.data(), int(normalized.size()))
                                     : 0;
        if (written > 0) {
            normalized.resize(written);
            text = std::move(normalized);
        }
    }
    if (options.caseFold) {
        const int size = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(),
                                       int(text.size()), nullptr, 0, nullptr, nullptr, 0);
        if (size > 0) {
            std::wstring lower(size, L'\0');
            if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), int(text.size()),
                              lower.data(), size, nullptr, nullptr, 0))
                text = std::move(lower);
        }
    }
    if (options.collapseWhitespace) {
        std::wstring result;
        result.reserve(text.size());
        bool pendingSpace = false;
        for (wchar_t c : text) {
            if (whitespace(c)) {
                pendingSpace = !result.empty();
                continue;
            }
            if (pendingSpace) result += L' ';
            pendingSpace = false;
            result += c;
        }
        text = std::move(result);
    }
    return text;
}

// Canonical hit ordering shared with fresh-linear references so result lists can be compared.
inline void sortHitsCanonical(std::vector<Hit>& hits, const std::vector<Block>& blocks) {
    auto orderOf = [&blocks](Id id) -> std::size_t {
        for (std::size_t i = 0; i < blocks.size(); ++i)
            if (blocks[i].id == id) return i;
        return blocks.size();
    };
    std::sort(hits.begin(), hits.end(), [&orderOf](const Hit& a, const Hit& b) {
        const std::size_t ao = orderOf(a.block), bo = orderOf(b.block);
        if (ao != bo) return ao < bo;
        if (a.begin != b.begin) return a.begin < b.begin;
        if (a.end != b.end) return a.end < b.end;
        if (a.block != b.block) return a.block < b.block;
        return a.revision < b.revision;
    });
}

enum class QueryMode { Literal, Regex };

enum class QueryPath {
    None,          // empty literal query
    Linear,        // full scan of every block/chain unit
    ShortLinear,   // literal shorter than three characters: separate full scan
    Trigram,       // trigram candidate list then substring verification
    Narrowed,      // literal prefix extension restricted to prior candidate units
    Restored,      // backspace/navigation restored a cached hit list with matching revisions
    RegexLinear,   // regex without a required literal: separate full scan
    RegexTrigram,  // regex with a required literal run filtered through the trigram index
    Invalid,       // malformed regex or empty regex
};

struct QueryOutcome {
    std::wstring query;
    std::wstring needle;
    QueryMode mode{QueryMode::Literal};
    QueryPath path{QueryPath::None};
    bool valid{true};
    bool usedTrigramIndex{false};
    bool narrowedFromPrefix{false};
    std::size_t candidateUnits{};
    std::size_t unitCount{};
    std::vector<Hit> hits;
};

struct QueryCacheConfig {
    // Documents whose total normalized text is at least this many characters build and use the
    // trigram index. Smaller documents stay on the in-memory linear scan.
    std::size_t trigramThresholdChars{512};
    bool enablePrefixNarrowing{true};
    bool enableHistory{true};
};

// Per-block normalized text cache + query hit lists + reading-chain adjacency. Query edits never
// run OCR: only block revision changes increment ocrJobs().
class QueryCache {
    struct Unit {
        bool chain{};
        std::vector<std::size_t> blockIndices;
        std::vector<std::size_t> offsets;
        std::wstring text;
    };
    struct HistoryEntry {
        std::wstring signature;
        std::uint64_t optionsKey{};
        QueryOutcome outcome;
        std::vector<std::size_t> candidateUnits;
    };

    QueryCacheConfig config_{};
    NormalizationOptions options_{};
    std::vector<Block> blocks_;
    std::vector<ReadingJoin> joins_;
    std::map<Id, std::map<std::pair<Id, std::uint64_t>, std::wstring>> normalizedCache_;
    std::vector<Unit> units_;
    std::unordered_map<std::wstring, std::vector<std::uint32_t>> trigrams_;
    std::size_t totalNormalizedChars_{};
    bool trigramReady_{};
    std::map<std::wstring, HistoryEntry> history_;
    std::wstring signature_;

    // Prefix-narrowing / history-validity state for the immediately previous literal query.
    bool lastLiteralValid_{false};
    std::wstring lastNeedle_;
    std::wstring lastSignature_;
    std::uint64_t lastOptionsKey_{};
    std::vector<std::size_t> lastCandidateUnits_;

    std::uint64_t ocrJobs_{};
    std::uint64_t queryEdits_{};
    std::uint64_t restoredCount_{};
    std::uint64_t narrowedCount_{};
    std::uint64_t normalizedCacheHits_{};
    std::uint64_t normalizedCacheMisses_{};
    std::uint64_t trigramQueries_{};
    std::uint64_t linearScans_{};

    static std::wstring buildSignature(const std::vector<Block>& blocks,
                                       const std::vector<ReadingJoin>& joins) {
        std::wstring signature;
        for (const auto& block : blocks) {
            signature += std::to_wstring(block.id);
            signature += L':';
            signature += std::to_wstring(block.revision);
            signature += L':';
            signature += block.original;
            signature += L';';
        }
        signature += L'|';
        for (const auto& join : joins) {
            signature += std::to_wstring(join.before);
            signature += L'>';
            signature += std::to_wstring(join.after);
            signature += static_cast<wchar_t>(L'0' + static_cast<int>(join.kind));
            signature += L';';
        }
        return signature;
    }

    std::size_t indexOfBlock(Id id) const {
        for (std::size_t i = 0; i < blocks_.size(); ++i)
            if (blocks_[i].id == id) return i;
        return blocks_.size();
    }

    void eraseBlockCache(Id id) { normalizedCache_.erase(id); }

    const std::wstring& normalizedFor(const Block& block) {
        auto& perBlock = normalizedCache_[block.id];
        const auto key = std::make_pair(block.revision, options_.key());
        auto found = perBlock.find(key);
        if (found != perBlock.end()) {
            ++normalizedCacheHits_;
            return found->second;
        }
        ++normalizedCacheMisses_;
        const std::wstring& source = block.original.empty() && !block.normalized.empty()
                                         ? block.normalized
                                         : block.original;
        auto inserted = perBlock.emplace(key, normalizeWithOptions(source, options_));
        return inserted.first->second;
    }

    void pruneHistory() {
        for (auto it = history_.begin(); it != history_.end();) {
            if (it->second.signature != signature_) it = history_.erase(it);
            else ++it;
        }
    }

    void ensureUnits() {
        units_.clear();
        trigrams_.clear();
        trigramReady_ = false;
        totalNormalizedChars_ = 0;
        signature_ = buildSignature(blocks_, joins_);

        std::vector<std::size_t> chainStart(blocks_.size(), 0), chainNext(blocks_.size(), 0);
        std::unordered_map<Id, std::size_t> byId;
        for (std::size_t i = 0; i < blocks_.size(); ++i)
            byId.emplace(blocks_[i].id, i);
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
        for (const auto& [parent, child] : edges) {
            if (outCount[parent] != 1 || inCount[child] != 1) continue;
            chainNext[parent] = blocks_[child].id;
            chainStart[child] = blocks_[parent].id;
        }
        auto findJoin = [&](Id before, Id after) -> const ReadingJoin* {
            for (const auto& join : joins_)
                if (join.before == before && join.after == after && join.joinable()) return &join;
            return nullptr;
        };

        // Single-block units.
        for (std::size_t i = 0; i < blocks_.size(); ++i) {
            const std::wstring& text = normalizedFor(blocks_[i]);
            if (text.empty()) continue;
            Unit unit;
            unit.chain = false;
            unit.blockIndices.push_back(i);
            unit.text = text;
            totalNormalizedChars_ += text.size();
            units_.push_back(std::move(unit));
        }

        // Joined reading chains are indexed as their own units so phrases crossing block
        // boundaries stay discoverable (adjacency metadata for phrases crossing blocks).
        std::vector<bool> visited(blocks_.size(), false);
        for (std::size_t start = 0; start < blocks_.size(); ++start) {
            if (visited[start] || chainStart[start] != 0) continue;
            std::vector<std::size_t> chain;
            std::wstring combined;
            std::vector<std::size_t> offsets;
            for (std::size_t cursor = start; cursor < blocks_.size();) {
                if (visited[cursor]) break;
                visited[cursor] = true;
                if (!chain.empty()) {
                    const Id previousId = blocks_[chain.back()].id;
                    const ReadingJoin* join = findJoin(previousId, blocks_[cursor].id);
                    if (!join) break;
                    const bool hyphenated = join->kind == ReadingJoinKind::Hyphenated &&
                                            !combined.empty() && combined.back() == L'-';
                    if (!hyphenated) combined += L' ';
                }
                chain.push_back(cursor);
                offsets.push_back(combined.size());
                combined += normalizedFor(blocks_[cursor]);
                if (!chainNext[cursor]) break;
                const std::size_t next = indexOfBlock(chainNext[cursor]);
                if (next >= blocks_.size()) break;
                cursor = next;
            }
            if (chain.size() < 2) continue;
            Unit unit;
            unit.chain = true;
            unit.blockIndices = std::move(chain);
            unit.offsets = std::move(offsets);
            unit.text = std::move(combined);
            totalNormalizedChars_ += unit.text.size();
            units_.push_back(std::move(unit));
        }

        if (totalNormalizedChars_ >= config_.trigramThresholdChars) {
            for (std::size_t u = 0; u < units_.size(); ++u) {
                const std::wstring& text = units_[u].text;
                for (std::size_t pos = 0; pos + 3 <= text.size(); ++pos) {
                    auto& posting = trigrams_[text.substr(pos, 3)];
                    if (posting.empty() || posting.back() != u)
                        posting.push_back(static_cast<std::uint32_t>(u));
                }
            }
            trigramReady_ = true;
        }
    }

    static bool intersectSorted(const std::vector<std::uint32_t>& a,
                                const std::vector<std::uint32_t>& b,
                                std::vector<std::uint32_t>& out) {
        out.clear();
        out.reserve(std::min(a.size(), b.size()));
        std::size_t i = 0, j = 0;
        while (i < a.size() && j < b.size()) {
            if (a[i] < b[j]) ++i;
            else if (b[j] < a[i]) ++j;
            else { out.push_back(a[i]); ++i; ++j; }
        }
        return !out.empty();
    }

    // Overlapping 3-char sequences -> sorted unit IDs; intersect shortest posting lists first.
    bool trigramCandidates(const std::wstring& needle, std::vector<std::size_t>& candidates) const {
        candidates.clear();
        if (!trigramReady_ || needle.size() < 3) return false;
        std::vector<const std::vector<std::uint32_t>*> lists;
        for (std::size_t pos = 0; pos + 3 <= needle.size(); ++pos) {
            const auto found = trigrams_.find(needle.substr(pos, 3));
            if (found == trigrams_.end()) return true;  // no unit can contain the needle
            lists.push_back(&found->second);
        }
        std::sort(lists.begin(), lists.end(), [](const auto* a, const auto* b) {
            if (a->size() != b->size()) return a->size() < b->size();
            return a < b;
        });
        std::vector<std::uint32_t> current = *lists.front(), next;
        for (std::size_t i = 1; i < lists.size() && !current.empty(); ++i) {
            if (!intersectSorted(current, *lists[i], next)) {
                current.clear();
                break;
            }
            current.swap(next);
        }
        candidates.assign(current.begin(), current.end());
        return true;
    }

    struct HitCollector {
        std::vector<Hit> hits;
        std::set<std::string> seen;
        std::set<std::size_t> hitUnits;
        void add(const Hit& hit) {
            const std::string key = std::to_string(hit.block) + ":" +
                                    std::to_string(hit.revision) + ":" +
                                    std::to_string(hit.begin) + ":" + std::to_string(hit.end);
            if (seen.insert(key).second) hits.push_back(hit);
        }
        void addAt(const Unit& unit, const std::vector<Block>& blocks, std::size_t pos,
                   std::size_t length) {
            const std::size_t end = pos + length;
            if (unit.chain) {
                std::size_t first = 0, last = 0;
                for (std::size_t i = 0; i < unit.offsets.size(); ++i) {
                    if (unit.offsets[i] <= pos) first = i;
                    if (unit.offsets[i] < end) last = i;
                }
                const Block& startBlock = blocks[unit.blockIndices[first]];
                const std::uint32_t localBegin =
                    static_cast<std::uint32_t>(pos - unit.offsets[first]);
                if (first != last) {
                    add(Hit{startBlock.id, startBlock.revision, localBegin,
                            static_cast<std::uint32_t>(localBegin + length)});
                    return;
                }
                add(Hit{startBlock.id, startBlock.revision, localBegin,
                        static_cast<std::uint32_t>(localBegin + length)});
                return;
            }
            const Block& block = blocks[unit.blockIndices.front()];
            add(Hit{block.id, block.revision, static_cast<std::uint32_t>(pos),
                    static_cast<std::uint32_t>(end)});
        }
    };

    void verifyLiteralUnits(const std::vector<std::size_t>& candidates, const std::wstring& needle,
                            HitCollector& collector) const {
        for (std::size_t u : candidates) {
            if (u >= units_.size()) continue;
            const Unit& unit = units_[u];
            std::size_t pos = 0;
            while ((pos = unit.text.find(needle, pos)) != std::wstring::npos) {
                collector.hitUnits.insert(u);
                collector.addAt(unit, blocks_, pos, needle.size());
                pos += needle.size();
            }
        }
    }

    // Longest run of regex characters with no special meaning, conservative: alternations and
    // character classes can satisfy a match without the literal, so they yield no required literal.
    static std::wstring requiredLiteral(const std::wstring& pattern) {
        if (pattern.find(L'|') != std::wstring::npos) return {};
        auto isMeta = [](wchar_t c) {
            return c == L'^' || c == L'$' || c == L'?' || c == L'*' || c == L'+' ||
                   c == L'(' || c == L')' || c == L'{' || c == L'}';
        };
        std::wstring best, current;
        bool inClass = false;
        for (std::size_t i = 0; i < pattern.size(); ++i) {
            const wchar_t c = pattern[i];
            if (c == L'\\') {
                current.clear();
                if (i + 1 < pattern.size()) ++i;
                continue;
            }
            if (inClass) {
                if (c == L']') inClass = false;
                continue;
            }
            if (c == L'[') {
                inClass = true;
                current.clear();
                continue;
            }
            if (c == L'.' || isMeta(c)) {
                current.clear();
                continue;
            }
            current += c;
            if (current.size() > best.size()) best = current;
        }
        if (best.size() < 3) return {};
        return best;
    }

    void verifyRegexUnits(const std::vector<std::size_t>& candidates, const std::wregex& expression,
                          HitCollector& collector) const {
        for (std::size_t u : candidates) {
            if (u >= units_.size()) continue;
            const Unit& unit = units_[u];
            const std::wstring& text = unit.text;
            std::size_t pos = 0;
            while (pos <= text.size()) {
                std::wsmatch match;
                const auto begin = text.cbegin() + static_cast<std::ptrdiff_t>(pos);
                if (!std::regex_search(begin, text.cend(), match, expression)) break;
                const std::size_t matchPos =
                    static_cast<std::size_t>(match[0].first - text.cbegin());
                const std::size_t length = static_cast<std::size_t>(match[0].length());
                if (length == 0) {
                    if (matchPos >= text.size()) break;
                    pos = matchPos + 1;  // guarantee forward progress on zero-length matches
                    continue;
                }
                collector.addAt(unit, blocks_, matchPos, length);
                pos = matchPos + length;
            }
        }
    }

    void markDirty() {
        ensureUnits();
        pruneHistory();
        lastLiteralValid_ = false;
    }

    // Replaces one block in place; returns true when text/revision actually changed.
    bool applyBlock(Id id, Block updated) {
        const std::size_t index = indexOfBlock(id);
        if (index >= blocks_.size()) return false;
        const bool changed = blocks_[index].revision != updated.revision ||
                             blocks_[index].original != updated.original ||
                             blocks_[index].pane != updated.pane ||
                             blocks_[index].normalized != updated.normalized;
        if (!changed) return false;
        eraseBlockCache(id);
        blocks_[index] = std::move(updated);
        ++ocrJobs_;
        markDirty();
        return true;
    }

    std::vector<std::size_t> allUnits() const {
        std::vector<std::size_t> all(units_.size());
        for (std::size_t i = 0; i < units_.size(); ++i) all[i] = i;
        return all;
    }

    static std::size_t hitCount(const QueryOutcome& outcome) { return outcome.hits.size(); }

public:
    QueryCache() = default;

    void setConfig(const QueryCacheConfig& config) {
        config_ = config;
        markDirty();
    }
    const QueryCacheConfig& config() const { return config_; }

    void setNormalizationOptions(const NormalizationOptions& options) {
        if (options == options_) return;
        options_ = options;
        markDirty();
    }
    const NormalizationOptions& normalizationOptions() const { return options_; }

    // Initial indexing. Blocks whose id+revision+original are already indexed keep their cache
    // entries and do not count as new OCR jobs; new/changed blocks do.
    void setBlocks(std::vector<Block> blocks, std::vector<ReadingJoin> joins = {}) {
        std::vector<Block> oldBlocks = blocks_;
        blocks_ = std::move(blocks);
        joins_ = std::move(joins);
        std::set<Id> kept;
        for (const auto& block : blocks_) {
            bool same = false;
            for (const auto& old : oldBlocks) {
                if (old.id == block.id) {
                    same = old.revision == block.revision && old.original == block.original &&
                           old.normalized == block.normalized;
                    break;
                }
            }
            if (same) {
                kept.insert(block.id);
            } else {
                eraseBlockCache(block.id);
                ++ocrJobs_;
            }
        }
        for (const auto& old : oldBlocks)
            if (kept.find(old.id) == kept.end()) eraseBlockCache(old.id);
        markDirty();
    }

    void setReadingJoins(std::vector<ReadingJoin> joins) {
        joins_ = std::move(joins);
        markDirty();
    }

    // A block revision change invalidates normalized cache entries for that block and every
    // cached hit list; it is an indexing/capture job, never triggered by typing.
    bool updateBlock(Block block) { return applyBlock(block.id, std::move(block)); }

    void removeBlock(Id id) {
        const std::size_t index = indexOfBlock(id);
        if (index >= blocks_.size()) return;
        blocks_.erase(blocks_.begin() + static_cast<std::ptrdiff_t>(index));
        eraseBlockCache(id);
        markDirty();
    }

    QueryOutcome setLiteralQuery(const std::wstring& query) {
        ++queryEdits_;
        QueryOutcome outcome;
        outcome.query = query;
        outcome.mode = QueryMode::Literal;
        const std::wstring needle = normalizeWithOptions(query, options_);
        outcome.needle = needle;
        outcome.unitCount = units_.size();
        if (needle.empty()) {
            outcome.path = QueryPath::None;
            outcome.hits.clear();
            lastLiteralValid_ = false;
            lastNeedle_.clear();
            outcome.unitCount = units_.size();
            return outcome;
        }

        const std::uint64_t optionKey = options_.key();
        const std::wstring historyKey = L"L|" + std::to_wstring(optionKey) + L"|" + needle;
        if (config_.enableHistory) {
            auto found = history_.find(historyKey);
            if (found != history_.end()) {
                if (found->second.signature == signature_ && found->second.optionsKey == optionKey) {
                    outcome = found->second.outcome;
                    outcome.path = QueryPath::Restored;
                    outcome.usedTrigramIndex = false;
                    outcome.narrowedFromPrefix = false;
                    outcome.unitCount = units_.size();
                    outcome.candidateUnits = found->second.candidateUnits.size();
                    lastCandidateUnits_ = found->second.candidateUnits;
                    lastNeedle_ = needle;
                    lastSignature_ = signature_;
                    lastOptionsKey_ = optionKey;
                    lastLiteralValid_ = true;
                    ++restoredCount_;
                    return outcome;
                }
                history_.erase(found);
            }
        }

        std::vector<std::size_t> candidates;
        QueryPath path = QueryPath::Linear;
        const bool canNarrow = config_.enablePrefixNarrowing && lastLiteralValid_ &&
                               lastSignature_ == signature_ && lastOptionsKey_ == optionKey &&
                               !lastNeedle_.empty() && needle.size() > lastNeedle_.size() &&
                               needle.compare(0, lastNeedle_.size(), lastNeedle_) == 0;
        if (canNarrow) {
            candidates = lastCandidateUnits_;
            path = QueryPath::Narrowed;
        } else if (trigramReady_ && needle.size() >= 3 &&
                   trigramCandidates(needle, candidates)) {
            path = QueryPath::Trigram;
        } else if (needle.size() < 3) {
            candidates = allUnits();
            path = QueryPath::ShortLinear;
        } else {
            candidates = allUnits();
            path = QueryPath::Linear;
        }

        HitCollector collector;
        verifyLiteralUnits(candidates, needle, collector);
        sortHitsCanonical(collector.hits, blocks_);

        outcome.path = path;
        outcome.usedTrigramIndex = path == QueryPath::Trigram;
        outcome.narrowedFromPrefix = path == QueryPath::Narrowed;
        outcome.candidateUnits = candidates.size();
        outcome.unitCount = units_.size();
        outcome.hits = std::move(collector.hits);
        if (path == QueryPath::Trigram) ++trigramQueries_;
        if (path == QueryPath::Narrowed) ++narrowedCount_;
        if (path == QueryPath::Linear || path == QueryPath::ShortLinear) ++linearScans_;

        // A longer literal occurrence can only live in a unit that already produced a hit for
        // this literal (including a joined chain unit for boundary-spanning candidates).
        std::vector<std::size_t> hitUnits(collector.hitUnits.begin(), collector.hitUnits.end());
        lastNeedle_ = needle;
        lastSignature_ = signature_;
        lastOptionsKey_ = optionKey;
        lastCandidateUnits_ = hitUnits;
        lastLiteralValid_ = true;
        if (config_.enableHistory)
            history_[historyKey] = HistoryEntry{signature_, optionKey, outcome, hitUnits};
        return outcome;
    }

    QueryOutcome setRegexQuery(const std::wstring& pattern) {
        ++queryEdits_;
        QueryOutcome outcome;
        outcome.query = pattern;
        outcome.needle = pattern;
        outcome.mode = QueryMode::Regex;
        outcome.unitCount = units_.size();
        lastLiteralValid_ = false;
        if (pattern.empty()) {
            outcome.valid = false;
            outcome.path = QueryPath::Invalid;
            return outcome;
        }
        const std::uint64_t optionKey = options_.key();
        const std::wstring historyKey = L"R|" + std::to_wstring(optionKey) + L"|" + pattern;
        if (config_.enableHistory) {
            auto found = history_.find(historyKey);
            if (found != history_.end() && found->second.signature == signature_ &&
                found->second.optionsKey == optionKey) {
                outcome = found->second.outcome;
                outcome.path = QueryPath::Restored;
                outcome.usedTrigramIndex = false;
                outcome.unitCount = units_.size();
                outcome.candidateUnits = found->second.candidateUnits.size();
                ++restoredCount_;
                return outcome;
            }
        }
        std::wregex expression;
        try {
            expression = std::wregex(pattern);
        } catch (const std::regex_error&) {
            outcome.valid = false;
            outcome.path = QueryPath::Invalid;
            return outcome;
        }

        const std::wstring literal = requiredLiteral(pattern);
        std::vector<std::size_t> candidates;
        QueryPath path = QueryPath::RegexLinear;
        if (!literal.empty() && trigramReady_) {
            trigramCandidates(literal, candidates);
            path = QueryPath::RegexTrigram;
        } else {
            candidates = allUnits();
        }
        HitCollector collector;
        verifyRegexUnits(candidates, expression, collector);
        sortHitsCanonical(collector.hits, blocks_);

        outcome.path = path;
        outcome.valid = true;
        outcome.usedTrigramIndex = path == QueryPath::RegexTrigram;
        outcome.candidateUnits = candidates.size();
        outcome.hits = std::move(collector.hits);
        if (path == QueryPath::RegexTrigram) ++trigramQueries_;
        else ++linearScans_;
        if (config_.enableHistory)
            history_[historyKey] = HistoryEntry{signature_, optionKey, outcome, candidates};
        return outcome;
    }

    // Convenience dispatch.
    QueryOutcome setQuery(const std::wstring& query, QueryMode mode = QueryMode::Literal) {
        return mode == QueryMode::Regex ? setRegexQuery(query) : setLiteralQuery(query);
    }

    // ---- inspection ----
    std::uint64_t ocrJobs() const { return ocrJobs_; }
    std::uint64_t queryEditCount() const { return queryEdits_; }
    std::uint64_t restoredCount() const { return restoredCount_; }
    std::uint64_t narrowedCount() const { return narrowedCount_; }
    std::uint64_t normalizedCacheHits() const { return normalizedCacheHits_; }
    std::uint64_t normalizedCacheMisses() const { return normalizedCacheMisses_; }
    std::uint64_t trigramQueryCount() const { return trigramQueries_; }
    std::uint64_t linearScanCount() const { return linearScans_; }
    std::size_t normalizedCacheSize() const {
        std::size_t size = 0;
        for (const auto& [id, entries] : normalizedCache_) {
            (void)id;
            size += entries.size();
        }
        return size;
    }
    bool trigramIndexReady() const { return trigramReady_; }
    std::size_t unitCount() const { return units_.size(); }
    std::size_t trigramCount() const { return trigrams_.size(); }
    const std::vector<Block>& blocks() const { return blocks_; }
    const std::vector<ReadingJoin>& joins() const { return joins_; }
    std::size_t hitCountOf(const QueryOutcome& outcome) const { return hitCount(outcome); }
    std::size_t historySize() const { return history_.size(); }
};

}  // namespace vf
