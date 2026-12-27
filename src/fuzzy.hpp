#pragma once
#include "document.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace vf {

// Feature 24 - OCR-aware matching.
//
// Exact search always runs first. Optional approximate matching compares OCR-derived candidates
// using a bounded weighted edit distance:
//   - 10 for an ordinary insertion, deletion or substitution,
//   - 3 for a measured visual substitution such as O <-> 0,
//   - 4 for a two-to-one substitution such as rn <-> m.
// The DP keeps three rows so the two-character transitions can be evaluated. With the starting
// budget of 4, "cornputer" matches "computer" (m -> rn costs 4) while an arbitrary one-letter
// typo (ordinary edit, cost 10) costs too much. Provider-derived text is matched exactly unless
// the caller explicitly asks for general fuzzy search. Short strings, identifiers and numeric
// amounts stay exact by default. Results are ranked exact first, then unambiguous OCR variants,
// then ambiguous variants (for example the genuine words "modern" and "modem" differing by
// rn <-> m), and every match maps back to its original source span for highlighting.

struct FuzzyOptions {
    int budget{4};                  // weighted distance budget for approximate matches
    int ordinaryCost{10};           // ordinary edit cost
    int visualCost{3};              // measured visual substitution, e.g. O <-> 0
    int twoToOneCost{4};            // two-to-one substitution, e.g. rn <-> m
    std::size_t minLetters{5};      // queries shorter than this stay exact by default
    bool approximateOcr{true};      // optional approximate matching on OCR-derived text
    bool generalFuzzy{false};       // explicit general fuzzy: provider text may be approximated too
    bool relaxExactTokens{false};   // explicit opt-in for short strings, identifiers, numeric amounts
};

// Where the matched text came from. Provider text keeps its exact spelling by default.
enum class MatchOrigin { Provider, Ocr };
enum class FuzzyMatchKind { Exact, Approximate };

struct FuzzyMatch {
    Id block{}, revision{};
    std::uint32_t begin{}, end{};              // normalized span in the block
    std::uint32_t sourceBegin{}, sourceEnd{};  // mapped span in Block::original
    std::wstring matched;                      // normalized matched text
    std::wstring sourceText;                   // original spelling mapped from the span
    int cost{};                                // 0 for exact; weighted distance for approximate
    FuzzyMatchKind kind{FuzzyMatchKind::Exact};
    MatchOrigin origin{MatchOrigin::Provider};
    bool ambiguousVariant{};                   // two-to-one variant that may be a different word
    int rankTier{};                            // 0 exact, 1 OCR variant, 2 ambiguous variant
};

// Detail of the optimal weighted alignment, used to classify two-to-one variants.
struct FuzzyEditDetail {
    int cost{};
    bool twoToOne{};           // optimal path used an rn <-> m transition
    bool candidateGainedRn{};  // pattern "m" matched text "rn" (candidate is one character longer)
};

inline wchar_t fuzzyLower(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

// Visual confusion pairs measured from OCR errors. Both directions are symmetric.
inline bool visualConfusion(wchar_t a, wchar_t b) {
    a = fuzzyLower(a);
    b = fuzzyLower(b);
    if (a == b) return false;
    static constexpr std::pair<wchar_t, wchar_t> pairs[] = {
        {L'o', L'0'}, {L'l', L'1'}, {L'i', L'1'}, {L's', L'5'}, {L'b', L'8'},
        {L'z', L'2'}, {L'g', L'6'}, {L'q', L'9'}, {L'g', L'9'},
    };
    for (const auto& [x, y] : pairs) {
        if ((a == x && b == y) || (a == y && b == x)) return true;
    }
    return false;
}

inline int fuzzySubstitutionCost(wchar_t a, wchar_t b, const FuzzyOptions& options) {
    if (a == b) return 0;
    if (visualConfusion(a, b)) return options.visualCost;
    return options.ordinaryCost;
}

namespace fuzzy_detail {

// Shared rolling-row DP. `flags` (when present) receives three rows of bit flags:
//   bit 0: an rn <-> m transition was used; bit 1: the candidate gained "rn" (pattern had "m").
// When `ceiling >= 0`, every cell is clamped to ceiling + 1 so the search stays bounded.
inline int distanceCore(const std::wstring& pattern, const std::wstring& text,
                        const FuzzyOptions& options, int ceiling, FuzzyEditDetail* detail) {
    const int m = static_cast<int>(pattern.size());
    const int n = static_cast<int>(text.size());
    const int impossible = ceiling >= 0 ? ceiling + 1 : 1000000000;
    auto capped = [&](int base, int cost) -> int {
        if (base >= impossible) return impossible;
        const long long sum = static_cast<long long>(base) + cost;
        return sum > impossible ? impossible : static_cast<int>(sum);
    };
    std::vector<int> costRows[3];
    std::vector<unsigned char> flagRows[3];
    for (int r = 0; r < 3; ++r) {
        costRows[r].assign(static_cast<std::size_t>(n) + 1, impossible);
        if (detail) flagRows[r].assign(static_cast<std::size_t>(n) + 1, 0);
    }
    // Row 0: empty pattern prefix against text prefixes.
    costRows[0][0] = 0;
    for (int j = 1; j <= n; ++j)
        costRows[0][static_cast<std::size_t>(j)] =
            capped(costRows[0][static_cast<std::size_t>(j) - 1], options.ordinaryCost);
    for (int i = 1; i <= m; ++i) {
        const int curIndex = i % 3;
        const int prevIndex = (i - 1) % 3;
        const int prev2Index = (i + 1) % 3;  // (i - 2) mod 3, only read when i >= 2
        int* cur = costRows[curIndex].data();
        const int* prev = costRows[prevIndex].data();
        const int* prev2 = i >= 2 ? costRows[prev2Index].data() : nullptr;
        unsigned char* curFlags = detail ? flagRows[curIndex].data() : nullptr;
        const unsigned char* prevFlags = detail ? flagRows[prevIndex].data() : nullptr;
        const unsigned char* prev2Flags = detail ? flagRows[prev2Index].data() : nullptr;
        cur[0] = capped(prev[0], options.ordinaryCost);
        if (detail) curFlags[0] = 0;
        for (int j = 1; j <= n; ++j) {
            int best = impossible;
            unsigned char bestFlags = 0;
            auto relax = [&](int value, unsigned char flags) {
                if (value < best || (value == best && (flags & 1) == 0 && (bestFlags & 1) != 0)) {
                    best = value;
                    bestFlags = flags;
                }
            };
            // Delete a pattern character.
            relax(capped(prev[j], options.ordinaryCost), prevFlags ? prevFlags[j] : 0);
            // Insert a text character.
            relax(capped(cur[j - 1], options.ordinaryCost), curFlags ? curFlags[j - 1] : 0);
            // Substitute one character for one character.
            relax(capped(prev[j - 1],
                         fuzzySubstitutionCost(pattern[static_cast<std::size_t>(i) - 1],
                                               text[static_cast<std::size_t>(j) - 1], options)),
                  prevFlags ? prevFlags[j - 1] : 0);
            // Two-to-one transition: pattern suffix "rn" against text character "m".
            if (i >= 2 && pattern[static_cast<std::size_t>(i) - 2] == L'r' &&
                pattern[static_cast<std::size_t>(i) - 1] == L'n' &&
                text[static_cast<std::size_t>(j) - 1] == L'm') {
                const unsigned char flags =
                    static_cast<unsigned char>((prev2Flags ? prev2Flags[j - 1] : 0) | 1u);
                relax(capped(prev2[j - 1], options.twoToOneCost), flags);
            }
            // Two-to-one transition: pattern character "m" against text suffix "rn".
            if (j >= 2 && pattern[static_cast<std::size_t>(i) - 1] == L'm' &&
                text[static_cast<std::size_t>(j) - 2] == L'r' &&
                text[static_cast<std::size_t>(j) - 1] == L'n') {
                const unsigned char flags =
                    static_cast<unsigned char>((prevFlags ? prevFlags[j - 2] : 0) | 1u | 2u);
                relax(capped(prev[j - 2], options.twoToOneCost), flags);
            }
            cur[j] = best;
            if (detail) curFlags[j] = bestFlags;
        }
    }
    const int result = costRows[m % 3][static_cast<std::size_t>(n)];
    if (detail) {
        detail->cost = result;
        const unsigned char flags = flagRows[m % 3][static_cast<std::size_t>(n)];
        detail->twoToOne = (flags & 1) != 0;
        detail->candidateGainedRn = (flags & 2) != 0;
    }
    return result;
}

}  // namespace fuzzy_detail

// Weighted edit distance between `pattern` and `text` using the configured integer costs and
// three retained DP rows. With `ceiling >= 0` cells above the ceiling are clamped to ceiling + 1,
// which preserves the comparison `cost <= ceiling`.
inline int weightedEditDistance(const std::wstring& pattern, const std::wstring& text,
                                const FuzzyOptions& options, int ceiling = -1) {
    return fuzzy_detail::distanceCore(pattern, text, options, ceiling, nullptr);
}

// Same distance plus the transition details needed to flag ambiguous two-to-one variants.
inline FuzzyEditDetail weightedEditDetailed(const std::wstring& pattern, const std::wstring& text,
                                            const FuzzyOptions& options, int ceiling = -1) {
    FuzzyEditDetail detail;
    fuzzy_detail::distanceCore(pattern, text, options, ceiling, &detail);
    return detail;
}

// OCR blocks carry visual locators; provider blocks carry range/control locators. Blocks without
// locators default to Provider because provider text must stay exact unless asked otherwise.
inline MatchOrigin blockOrigin(const Block& block) {
    if (!block.locations.empty()) {
        const bool allVisual = std::all_of(block.locations.begin(), block.locations.end(),
            [](const Locator& locator) { return std::holds_alternative<VisualRef>(locator); });
        if (allVisual) return MatchOrigin::Ocr;
    }
    return MatchOrigin::Provider;
}

// Identifiers and numeric amounts contain a digit or a non-letter, non-space character.
inline bool fuzzyTokenIsExactOnly(const std::wstring& normalized) {
    for (wchar_t c : normalized) {
        if (c == L' ') continue;
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c >= 0x80) continue;
        return true;
    }
    return false;
}

// Whether approximate matching is allowed for this normalized query under `options`.
inline bool approximateQueryAllowed(const std::wstring& needle, const FuzzyOptions& options) {
    if (!options.approximateOcr || options.budget <= 0 || needle.empty()) return false;
    if (options.relaxExactTokens) return true;
    if (needle.size() < options.minLetters) return false;   // short strings stay exact
    if (fuzzyTokenIsExactOnly(needle)) return false;        // identifiers/amounts stay exact
    return true;
}

// Maximum candidate-length difference that can still fit inside the budget. This deliberately
// allows a length difference so two-to-one substitutions are never filtered out.
inline int fuzzyMaxLengthDelta(const FuzzyOptions& options) {
    int delta = 0;
    if (options.twoToOneCost > 0) delta = std::max(delta, options.budget / options.twoToOneCost);
    if (options.ordinaryCost > 0) delta = std::max(delta, options.budget / options.ordinaryCost);
    if (options.visualCost > 0) delta = std::max(delta, options.budget / options.visualCost);
    return delta;
}

namespace fuzzy_detail {

inline bool rnLooksLikeWordPart(const std::wstring& candidate, std::size_t rnIndex) {
    const std::size_t after = rnIndex + 2;
    if (after >= candidate.size()) return true;  // "modern": rn ends the token
    const wchar_t c = candidate[after];
    return c == L'a' || c == L'e' || c == L'i' || c == L'o' || c == L'u' || c == L'y';
}

// Two-to-one variants are marked ambiguous when they could equally be a different genuine word:
//   - pattern "rn" collapsed into candidate "m" (lossy, e.g. "modern" -> "modem"), or
//   - pattern "m" read as candidate "rn" where the rn ends the token or precedes a vowel
//     (e.g. "modem" -> "modern"); inside a word such as "cornputer" (rn before p) it is a
//     recognizable OCR split, not an ambiguity.
inline bool ambiguousTwoToOne(const std::wstring& candidate, const FuzzyEditDetail& detail) {
    if (!detail.twoToOne) return false;
    if (!detail.candidateGainedRn) return true;
    for (std::size_t i = 1; i + 1 < candidate.size(); ++i) {
        if (candidate[i] == L'r' && candidate[i + 1] == L'n') {
            return rnLooksLikeWordPart(candidate, i);
        }
    }
    return true;
}

inline FuzzyMatch makeFuzzyMatch(const Block& block, std::uint32_t begin, std::uint32_t end,
                                 int cost, FuzzyMatchKind kind, bool ambiguous) {
    FuzzyMatch match;
    match.block = block.id;
    match.revision = block.revision;
    match.begin = begin;
    match.end = end;
    if (const auto span = sourceSpanFor(block, begin, end)) {
        match.sourceBegin = span->begin;
        match.sourceEnd = span->end;
        if (span->end <= block.original.size())
            match.sourceText = block.original.substr(span->begin, span->end - span->begin);
    } else {
        match.sourceBegin = begin;
        match.sourceEnd = end;
    }
    match.matched = block.normalized.substr(begin, end - begin);
    match.cost = cost;
    match.kind = kind;
    match.origin = blockOrigin(block);
    match.ambiguousVariant = ambiguous;
    match.rankTier = kind == FuzzyMatchKind::Exact ? 0 : (ambiguous ? 2 : 1);
    return match;
}

}  // namespace fuzzy_detail

// Searches `blocks` for `query`: exact occurrences first, then (when allowed) bounded approximate
// occurrences on OCR-derived text. Approximate candidates are tried on every window whose length
// differs from the query by at most the budget's length delta, so a strict exact trigram
// intersection is never used. Every result carries the mapped original source span.
// Ranking: exact (document order), unambiguous OCR variants (cost, then document order),
// ambiguous variants (cost, then document order).
inline std::vector<FuzzyMatch> searchFuzzy(const std::vector<Block>& blocks,
                                           const std::wstring& query,
                                           const FuzzyOptions& options = {}) {
    std::vector<FuzzyMatch> results;
    const std::wstring needle = normalize(query);
    if (needle.empty()) return results;

    struct Candidate {
        std::uint32_t begin{}, end{};
        int cost{};
        bool ambiguous{};
    };

    for (const Block& block : blocks) {
        const std::wstring& text = block.normalized;
        if (text.empty()) continue;
        const MatchOrigin origin = blockOrigin(block);

        // 1. Exact occurrences.
        std::vector<std::pair<std::uint32_t, std::uint32_t>> exactSpans;
        std::size_t pos = 0;
        while ((pos = text.find(needle, pos)) != std::wstring::npos) {
            const auto begin = static_cast<std::uint32_t>(pos);
            const auto end = static_cast<std::uint32_t>(pos + needle.size());
            exactSpans.push_back({begin, end});
            results.push_back(fuzzy_detail::makeFuzzyMatch(block, begin, end, 0,
                                                           FuzzyMatchKind::Exact, false));
            pos += needle.size();
        }

        // 2. Optional approximate occurrences: OCR text only unless explicit general fuzzy.
        if (!approximateQueryAllowed(needle, options)) continue;
        if (origin == MatchOrigin::Provider && !options.generalFuzzy) continue;
        const std::size_t n = text.size();
        const std::size_t m = needle.size();
        const int maxDelta = fuzzyMaxLengthDelta(options);
        std::vector<Candidate> candidates;
        for (int delta = -maxDelta; delta <= maxDelta; ++delta) {
            const long long signedLength = static_cast<long long>(m) + delta;
            if (signedLength <= 0) continue;
            const std::size_t length = static_cast<std::size_t>(signedLength);
            if (length > n) continue;
            for (std::size_t start = 0; start + length <= n; ++start) {
                const std::wstring window = text.substr(start, length);
                const FuzzyEditDetail detail =
                    weightedEditDetailed(needle, window, options, options.budget);
                if (detail.cost <= 0 || detail.cost > options.budget) continue;
                candidates.push_back({static_cast<std::uint32_t>(start),
                                      static_cast<std::uint32_t>(start + length),
                                      detail.cost,
                                      fuzzy_detail::ambiguousTwoToOne(window, detail)});
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            if (a.begin != b.begin) return a.begin < b.begin;
            if (a.cost != b.cost) return a.cost < b.cost;
            return (a.end - a.begin) < (b.end - b.begin);
        });
        std::vector<std::pair<std::uint32_t, std::uint32_t>> accepted = exactSpans;
        for (const Candidate& candidate : candidates) {
            bool overlaps = false;
            for (const auto& span : accepted) {
                if (candidate.begin < span.second && span.first < candidate.end) {
                    overlaps = true;
                    break;
                }
            }
            if (overlaps) continue;
            accepted.push_back({candidate.begin, candidate.end});
            results.push_back(fuzzy_detail::makeFuzzyMatch(block, candidate.begin, candidate.end,
                                                           candidate.cost,
                                                           FuzzyMatchKind::Approximate,
                                                           candidate.ambiguous));
        }
    }

    // Rank exact first, then unambiguous OCR variants, then ambiguous variants; stable so
    // document order is kept within an equal rank and cost.
    std::stable_sort(results.begin(), results.end(), [](const FuzzyMatch& a, const FuzzyMatch& b) {
        if (a.rankTier != b.rankTier) return a.rankTier < b.rankTier;
        if (a.rankTier != 0 && a.cost != b.cost) return a.cost < b.cost;
        return false;
    });
    return results;
}

// Convenience grouping for a UI that lists confident results and ambiguous variants separately.
struct FuzzyGrouping {
    std::vector<FuzzyMatch> exact;
    std::vector<FuzzyMatch> ocrVariants;
    std::vector<FuzzyMatch> ambiguousVariants;
};

inline FuzzyGrouping groupFuzzyMatches(const std::vector<FuzzyMatch>& ranked) {
    FuzzyGrouping grouping;
    for (const FuzzyMatch& match : ranked) {
        if (match.kind == FuzzyMatchKind::Exact) grouping.exact.push_back(match);
        else if (match.ambiguousVariant) grouping.ambiguousVariants.push_back(match);
        else grouping.ocrVariants.push_back(match);
    }
    return grouping;
}

}  // namespace vf
