#pragma once
// Pure deterministic model for search by meaning (PLANS.md P4, feature 39).
// Passages are split at paragraph and control boundaries and keep exact block/revision
// associations. Exact literal search stays independent; an optional semantic pass ranks
// passages with a fixed offline concept/term lexicon (no network, no ML dependencies) and
// highlights the supporting terms. Memory and latency are recorded, not assumed.
#include "document.hpp"
#include "search.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vf {

enum class BoundaryKind { None, Paragraph, Control };

struct MarkedBlock {
    Block block;
    BoundaryKind boundaryAfter{BoundaryKind::None};
};

// Exact underlying block revision and normalized span contributing to a passage.
struct PassageBlockRef {
    Id block{}, revision{};
    std::uint32_t begin{}, end{};
};

struct PassageBlockPlacement {
    std::size_t offset{};   // start in passage.text
    std::size_t length{};   // normalized block length placed at offset
    PassageBlockRef ref;
};

struct Passage {
    Id id{};
    std::size_t index{};
    std::wstring text;  // normalized text of contiguous blocks joined by single spaces
    std::vector<PassageBlockPlacement> blocks;
};

// Splits the block sequence at every paragraph/control boundary. Blocks after a boundary
// start a new passage; the passage never crosses a boundary, and each passage records the
// exact block id + revision + span of every block it contains.
inline std::vector<Passage> buildPassages(const std::vector<MarkedBlock>& marked) {
    std::vector<Passage> passages;
    Id nextId = 1;
    Passage current;
    auto flush = [&]() {
        if (current.text.empty() && current.blocks.empty()) return;
        current.id = nextId++;
        current.index = passages.size();
        passages.push_back(std::move(current));
        current = Passage{};
    };
    for (const auto& entry : marked) {
        const std::wstring& normalized = entry.block.normalized;
        if (!normalized.empty()) {
            if (!current.text.empty()) current.text += L' ';
            PassageBlockPlacement placement;
            placement.offset = current.text.size();
            placement.length = normalized.size();
            placement.ref = PassageBlockRef{entry.block.id, entry.block.revision, 0,
                                            static_cast<std::uint32_t>(normalized.size())};
            current.text += normalized;
            current.blocks.push_back(std::move(placement));
        }
        if (entry.boundaryAfter != BoundaryKind::None) flush();
    }
    flush();
    return passages;
}

// Maps a highlight span in passage coordinates back to exact block revisions/spans.
struct BlockHighlight {
    Id block{}, revision{};
    std::uint32_t begin{}, end{};
    bool operator==(const BlockHighlight&) const = default;
};

inline std::vector<BlockHighlight> mapPassageSpan(const Passage& passage, TextSpan span) {
    std::vector<BlockHighlight> result;
    if (span.end <= span.begin) return result;
    for (const auto& placement : passage.blocks) {
        const std::size_t blockStart = placement.offset;
        const std::size_t blockEnd = placement.offset + placement.length;
        const std::size_t begin = std::max(span.begin, blockStart);
        const std::size_t end = std::min(span.end, blockEnd);
        if (end <= begin) continue;
        BlockHighlight highlight;
        highlight.block = placement.ref.block;
        highlight.revision = placement.ref.revision;
        highlight.begin = placement.ref.begin + static_cast<std::uint32_t>(begin - blockStart);
        highlight.end = placement.ref.begin + static_cast<std::uint32_t>(end - blockStart);
        result.push_back(highlight);
    }
    return result;
}

inline std::wstring passageExcerpt(const std::wstring& text, std::size_t focus, std::size_t radius) {
    if (text.empty()) return {};
    const std::size_t begin = focus > radius ? focus - radius : 0;
    const std::size_t finish = std::min(text.size(), focus + radius);
    std::wstring excerpt;
    if (begin > 0) excerpt += L"\u2026";
    excerpt += text.substr(begin, finish - begin);
    if (finish < text.size()) excerpt += L"\u2026";
    return excerpt;
}

// ---------------------------------------------------------------------------------------------
// Exact literal search over passages (independent of the semantic pass).
// ---------------------------------------------------------------------------------------------

struct ExactPassageHit {
    Id passage{}, version{};
    std::size_t index{};
    TextSpan span{};
    std::vector<BlockHighlight> blocks;
    std::wstring excerpt;
};

inline std::vector<ExactPassageHit> exactPassageSearch(const std::vector<Passage>& passages,
                                                       const std::wstring& query) {
    std::vector<ExactPassageHit> hits;
    const std::wstring needle = normalize(query);
    if (needle.empty()) return hits;
    for (const auto& passage : passages) {
        std::size_t pos = 0;
        while ((pos = passage.text.find(needle, pos)) != std::wstring::npos) {
            ExactPassageHit hit;
            hit.passage = passage.id;
            hit.index = passage.index;
            hit.span = TextSpan{pos, pos + needle.size()};
            hit.blocks = mapPassageSpan(passage, hit.span);
            hit.excerpt = passageExcerpt(passage.text, pos, 36);
            hits.push_back(std::move(hit));
            pos += needle.size();
        }
    }
    return hits;
}

// ---------------------------------------------------------------------------------------------
// Deterministic offline semantic ranking: normalized term/concept weights.
// ---------------------------------------------------------------------------------------------

struct SemanticConcept {
    std::wstring name;
    double weight{1.0};
    std::vector<std::pair<std::wstring, double>> terms;  // normalized surface term, term weight
};

struct SemanticTermBinding {
    std::wstring conceptName;
    double weight{1.0};
};

class SemanticLexicon {
public:
    std::vector<SemanticConcept> concepts;
    std::unordered_map<std::wstring, std::vector<SemanticTermBinding>> index;
    std::unordered_map<std::wstring, double> conceptWeights;

    void add(SemanticConcept entry) {
        conceptWeights[entry.name] = entry.weight;
        for (const auto& [term, weight] : entry.terms)
            index[term].push_back(SemanticTermBinding{entry.name, weight});
        concepts.push_back(std::move(entry));
    }

    SemanticLexicon() {
        add({L"decrease", 1.6,
             {{L"reduce", 1.0}, {L"reduces", 1.0}, {L"reducing", 1.0}, {L"reduction", 1.0},
              {L"lower", 1.0}, {L"lowers", 1.0}, {L"lowering", 1.0}, {L"decrease", 1.0},
              {L"decreases", 1.0}, {L"cut", 0.9}, {L"cuts", 0.9}, {L"less", 0.75},
              {L"minimize", 0.9}, {L"save", 0.95}, {L"saves", 0.95}, {L"saver", 0.95},
              {L"saving", 0.95}, {L"limit", 0.7}, {L"limits", 0.7}, {L"limiting", 0.7},
              {L"dim", 0.8}, {L"turn down", 0.95}, {L"cut down", 0.9},
              // Indonesian / Malay
              {L"kurangi", 1.0}, {L"mengurangi", 1.0}, {L"hemat", 0.95}, {L"menghemat", 0.95},
              {L"rendah", 0.8}, {L"merendahkan", 0.8}, {L"matikan", 0.9}, {L"kecilkan", 0.9},
              // Spanish
              {L"reducir", 1.0}, {L"bajar", 0.95}, {L"disminuir", 0.95},
              {L"ahorrar", 0.95}, {L"menos", 0.75}, {L"apagar", 0.9}}});
        add({L"energy", 1.6,
             {{L"power", 1.0}, {L"energy", 0.9}, {L"battery", 0.95}, {L"batteries", 0.95},
              {L"electricity", 0.65}, {L"electrical", 0.65}, {L"charge", 0.7},
              {L"charges", 0.7}, {L"watt", 0.7}, {L"watts", 0.7}, {L"kilowatt", 0.65},
              {L"drain", 0.75}, {L"drains", 0.75},
              // Indonesian / Malay
              {L"daya", 1.0}, {L"energi", 0.9}, {L"baterai", 0.95}, {L"batre", 0.85},
              {L"listrik", 0.65}, {L"cas", 0.7},
              // Spanish
              {L"energía", 1.0}, {L"energia", 1.0}, {L"batería", 0.95}, {L"bateria", 0.95},
              {L"electricidad", 0.65}, {L"carga", 0.7}, {L"vatio", 0.7}}});
        add({L"usage", 1.35,
             {{L"use", 1.0}, {L"uses", 0.95}, {L"using", 1.0}, {L"usage", 0.95},
              {L"consumption", 0.95}, {L"consume", 0.9}, {L"consumes", 0.9},
              {L"spending", 0.6}, {L"drain", 0.7}, {L"drains", 0.7},
              // Indonesian / Malay
              {L"pakai", 1.0}, {L"memakai", 1.0}, {L"penggunaan", 0.95}, {L"konsumsi", 0.95},
              {L"pemakaian", 0.9},
              // Spanish
              {L"uso", 1.0}, {L"usar", 1.0}, {L"consumo", 0.95}, {L"gasto", 0.8}}});
        add({L"display", 0.8,
             {{L"display", 0.9}, {L"screen", 0.9}, {L"brightness", 1.0}, {L"monitor", 0.8},
              {L"backlight", 0.9}, {L"panel", 0.7},
              // Indonesian / Malay
              {L"layar", 0.9}, {L"kecerahan", 1.0}, {L"terang", 0.8}, {L"redup", 0.8},
              // Spanish
              {L"pantalla", 0.9}, {L"brillo", 1.0}, {L"luminosidad", 0.9}}});
        add({L"money", 0.5,
             {{L"bill", 0.8}, {L"bills", 0.8}, {L"cost", 0.8}, {L"costs", 0.8},
              {L"price", 0.7}, {L"money", 0.6}, {L"monthly", 0.5}, {L"payment", 0.6},
              // Indonesian / Malay
              {L"tagihan", 0.8}, {L"biaya", 0.8}, {L"harga", 0.7}, {L"bayar", 0.6},
              // Spanish
              {L"factura", 0.8}, {L"coste", 0.8}, {L"costo", 0.8}, {L"precio", 0.7},
              {L"pago", 0.6}}});
        add({L"setting", 0.9,
             {{L"setting", 1.0}, {L"settings", 1.0}, {L"option", 0.8}, {L"options", 0.8},
              {L"toggle", 0.9}, {L"switch", 0.8}, {L"enable", 0.9}, {L"enabled", 0.9},
              {L"turn on", 1.0}, {L"mode", 0.8}, {L"slider", 0.8}, {L"adjust", 0.8},
              {L"adjusting", 0.8},
              // Indonesian / Malay
              {L"pengaturan", 1.0}, {L"atur", 1.0}, {L"mengatur", 1.0}, {L"opsi", 0.8},
              {L"sakelar", 0.85}, {L"aktifkan", 0.9}, {L"nonaktifkan", 0.9}, {L"geser", 0.8},
              // Spanish
              {L"configuración", 1.0}, {L"configuracion", 1.0}, {L"ajuste", 0.9},
              {L"ajustar", 0.9}, {L"opción", 0.8}, {L"opcion", 0.8}, {L"activar", 0.9},
              {L"desactivar", 0.9}, {L"interruptor", 0.85}, {L"modo", 0.8}}});
        add({L"life", 0.5,
             {{L"life", 0.9}, {L"extend", 0.8}, {L"extends", 0.8}, {L"longer", 0.7},
              {L"duration", 0.6},
              // Indonesian / Malay
              {L"umur", 0.8}, {L"usia", 0.7}, {L"tahan", 0.7}, {L"durasi", 0.6},
              // Spanish
              {L"vida", 0.8}, {L"durar", 0.6}, {L"duración", 0.6}, {L"duracion", 0.6}}});
    }
};

inline const SemanticLexicon& defaultSemanticLexicon() {
    static const SemanticLexicon lexicon;
    return lexicon;
}

struct SemanticToken {
    std::wstring text;
    std::size_t begin{}, end{};
};

inline std::vector<SemanticToken> tokenizeSemantic(const std::wstring& text) {
    std::vector<SemanticToken> tokens;
    std::size_t i = 0;
    while (i < text.size()) {
        const wchar_t c = text[i];
        const bool tokenChar = (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') ||
                               (c >= 0x80 && c != 0x2026 && c != 0x2019 && c != 0x2018);
        if (!tokenChar) { ++i; continue; }
        const std::size_t begin = i;
        while (i < text.size()) {
            const wchar_t d = text[i];
            const bool inner = (d >= L'a' && d <= L'z') || (d >= L'0' && d <= L'9') ||
                               (d >= 0x80 && d != 0x2026 && d != 0x2019 && d != 0x2018);
            if (!inner) break;
            ++i;
        }
        tokens.push_back(SemanticToken{text.substr(begin, i - begin), begin, i});
    }
    return tokens;
}

struct SemanticMetrics {
    std::size_t passagesScanned{};
    std::size_t tokensScanned{};
    std::size_t lexiconTerms{};
    std::size_t conceptComparisons{};
    std::size_t passageBytes{};
    std::size_t lexiconBytes{};
    std::size_t scratchBytes{};
    std::size_t memoryBytes{};
    long long latencyMicroseconds{};
    std::size_t deterministicWorkUnits{};
};

struct SemanticOptions {
    bool runSemanticPass{true};
    std::size_t maxResults{};  // 0 keeps every ranked hit
};

struct SemanticHit {
    Id passage{}, version{};
    std::size_t index{};
    double score{};
    int matchedConcepts{}, queryConcepts{};
    std::vector<std::wstring> concepts;  // supporting query concepts, sorted
    std::vector<TextSpan> highlights;    // supporting term spans in passage.text
    std::vector<BlockHighlight> blockHighlights;
    bool literalPhrasePresent{};
    std::wstring excerpt;
};

struct SemanticSearchResult {
    std::wstring query;
    bool literalPresent{};
    bool semanticPassApplied{};
    std::vector<ExactPassageHit> exactHits;  // independent exact text search results
    std::vector<SemanticHit> hits;           // ranked by semantic score
    SemanticMetrics metrics;
    std::wstring notice;
    bool literalAbsent() const { return !literalPresent; }
};

inline std::size_t estimatePassageBytes(const std::vector<Passage>& passages) {
    std::size_t bytes = 0;
    for (const auto& passage : passages) {
        bytes += sizeof(Passage) + passage.text.size() * sizeof(wchar_t) +
                 passage.blocks.capacity() * sizeof(PassageBlockPlacement);
    }
    return bytes;
}

inline std::size_t estimateLexiconBytes(const SemanticLexicon& lexicon) {
    std::size_t bytes = sizeof(SemanticLexicon) +
                        lexicon.concepts.capacity() * sizeof(SemanticConcept);
    for (const auto& entry : lexicon.concepts) {
        bytes += entry.name.size() * sizeof(wchar_t) + entry.terms.capacity() *
                sizeof(std::pair<std::wstring, double>);
        for (const auto& [term, weight] : entry.terms) {
            (void)weight;
            bytes += term.size() * sizeof(wchar_t);
        }
    }
    bytes += lexicon.index.size() * (sizeof(std::wstring) + sizeof(std::vector<SemanticTermBinding>) + 16);
    return bytes;
}

inline SemanticSearchResult semanticPassageSearch(const std::vector<Passage>& passages,
                                                  const std::wstring& query,
                                                  const SemanticOptions& options = {},
                                                  const SemanticLexicon& lexicon =
                                                      defaultSemanticLexicon()) {
    const auto started = std::chrono::steady_clock::now();
    SemanticSearchResult result;
    result.query = query;
    const std::wstring needle = normalize(query);
    result.exactHits = exactPassageSearch(passages, query);
    result.literalPresent = !result.exactHits.empty();

    SemanticMetrics metrics;
    metrics.passagesScanned = passages.size();
    metrics.lexiconTerms = lexicon.index.size();
    metrics.passageBytes = estimatePassageBytes(passages);
    metrics.lexiconBytes = estimateLexiconBytes(lexicon);

    if (options.runSemanticPass && !needle.empty()) {
        result.semanticPassApplied = true;
        const auto queryTokens = tokenizeSemantic(needle);
        // Normalized query concept weights.
        std::map<std::wstring, double> queryWeights;
        for (std::size_t i = 0; i < queryTokens.size();) {
            bool phrase = false;
            if (i + 1 < queryTokens.size()) {
                const std::wstring combined = queryTokens[i].text + L" " + queryTokens[i + 1].text;
                const auto found = lexicon.index.find(combined);
                if (found != lexicon.index.end()) {
                    for (const auto& binding : found->second)
                        queryWeights[binding.conceptName] += binding.weight;
                    i += 2;
                    phrase = true;
                }
            }
            if (phrase) continue;
            const auto found = lexicon.index.find(queryTokens[i].text);
            if (found != lexicon.index.end())
                for (const auto& binding : found->second)
                    queryWeights[binding.conceptName] += binding.weight;
            ++i;
        }
        for (auto& [name, weight] : queryWeights) {
            (void)name;
            weight = std::min(1.5, weight);
        }
        const int queryConceptCount = static_cast<int>(queryWeights.size());
        for (const auto& passage : passages) {
            const auto tokens = tokenizeSemantic(passage.text);
            metrics.tokensScanned += tokens.size();
            metrics.scratchBytes += tokens.capacity() * sizeof(SemanticToken);
            std::map<std::wstring, std::pair<double, int>> conceptHits;  // max term weight, count
            std::vector<TextSpan> termSpans;
            for (std::size_t i = 0; i < tokens.size();) {
                bool phrase = false;
                if (i + 1 < tokens.size()) {
                    const std::wstring combined = tokens[i].text + L" " + tokens[i + 1].text;
                    const auto found = lexicon.index.find(combined);
                    if (found != lexicon.index.end()) {
                        phrase = true;
                        for (const auto& binding : found->second) {
                            if (!queryWeights.count(binding.conceptName)) continue;
                            auto& entry = conceptHits[binding.conceptName];
                            entry.first = std::max(entry.first, binding.weight);
                            ++entry.second;
                            termSpans.push_back(TextSpan{tokens[i].begin, tokens[i + 1].end});
                        }
                        i += 2;
                    }
                }
                if (phrase) continue;
                const auto found = lexicon.index.find(tokens[i].text);
                if (found != lexicon.index.end()) {
                    for (const auto& binding : found->second) {
                        if (!queryWeights.count(binding.conceptName)) continue;
                        auto& entry = conceptHits[binding.conceptName];
                        entry.first = std::max(entry.first, binding.weight);
                        ++entry.second;
                        termSpans.push_back(TextSpan{tokens[i].begin, tokens[i].end});
                    }
                }
                ++i;
            }
            std::vector<TextSpan> literalSpans;
            for (const auto& exact : result.exactHits) {
                if (exact.passage != passage.id) continue;
                literalSpans.push_back(exact.span);
            }
            if (conceptHits.empty() && literalSpans.empty()) continue;
            double raw = 0.0;
            std::vector<std::wstring> concepts;
            for (const auto& [name, queryWeight] : queryWeights) {
                ++metrics.conceptComparisons;
                const auto hit = conceptHits.find(name);
                if (hit == conceptHits.end()) continue;
                const double conceptWeight = lexicon.conceptWeights.at(name);
                const double coverage = std::min(1.1, hit->second.first + 0.05 * double(hit->second.second - 1));
                raw += queryWeight * conceptWeight * coverage;
                concepts.push_back(name);
            }
            // A literal phrase match keeps supporting passages visible in the ranked list even
            // when the query carries no known concept terms; the exact hit is still separate.
            const double literalBoost = literalSpans.empty() ? 0.0 : 1.0;
            if (raw <= 0.0 && literalBoost <= 0.0) continue;
            // Mild length normalization keeps long paragraphs from winning on size alone.
            const double lengthNorm = 1.0 + 0.1 * std::log(1.0 + double(tokens.size()) / 10.0);
            SemanticHit hit;
            hit.passage = passage.id;
            hit.index = passage.index;
            hit.score = (raw + literalBoost) / lengthNorm;
            hit.matchedConcepts = static_cast<int>(concepts.size());
            hit.queryConcepts = queryConceptCount;
            hit.concepts = concepts;
            hit.literalPhrasePresent = !literalSpans.empty();
            // Supporting highlights: semantic term spans, plus exact phrase spans when present.
            std::vector<TextSpan> spans = std::move(termSpans);
            for (const auto& span : literalSpans) spans.push_back(span);
            std::sort(spans.begin(), spans.end(), [](const TextSpan& a, const TextSpan& b) {
                if (a.begin != b.begin) return a.begin < b.begin;
                return a.end < b.end;
            });
            spans.erase(std::unique(spans.begin(), spans.end(),
                                    [](const TextSpan& a, const TextSpan& b) {
                                        return a.begin == b.begin && a.end == b.end;
                                    }),
                        spans.end());
            hit.highlights = spans;
            for (const auto& span : hit.highlights) {
                for (auto& blockHighlight : mapPassageSpan(passage, span))
                    hit.blockHighlights.push_back(blockHighlight);
            }
            const std::size_t focus = hit.highlights.empty() ? 0 : hit.highlights.front().begin;
            hit.excerpt = passageExcerpt(passage.text, focus, 44);
            metrics.scratchBytes += hit.highlights.capacity() * sizeof(TextSpan) +
                                    hit.blockHighlights.capacity() * sizeof(BlockHighlight);
            result.hits.push_back(std::move(hit));
        }
        std::sort(result.hits.begin(), result.hits.end(), [](const SemanticHit& a,
                                                              const SemanticHit& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.index < b.index;
        });
        if (options.maxResults > 0 && result.hits.size() > options.maxResults)
            result.hits.resize(options.maxResults);
        result.notice = result.literalPresent
            ? L"literal phrase found; semantic ranking shown separately"
            : L"literal phrase absent; showing passages by semantic match";
    } else {
        result.notice = result.literalPresent ? L"literal phrase found"
                                              : L"literal phrase absent";
    }
    metrics.memoryBytes = metrics.passageBytes + metrics.lexiconBytes + metrics.scratchBytes;
    metrics.deterministicWorkUnits = metrics.tokensScanned + metrics.conceptComparisons;
    const auto finished = std::chrono::steady_clock::now();
    metrics.latencyMicroseconds =
        std::chrono::duration_cast<std::chrono::microseconds>(finished - started).count();
    result.metrics = metrics;
    return result;
}

}  // namespace vf
