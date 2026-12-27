#include "../src/change_detect.hpp"
#include "../src/invalidation.hpp"
#include "../src/manual_tracking.hpp"
#include "../src/query_cache.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <regex>
#include <string>
#include <utility>
#include <vector>

using namespace vf;

static int failures = 0;
static int total = 0;

static void check(bool condition, const std::string& name) {
    ++total;
    if (condition) {
        std::cout << "PASS " << name << '\n';
    } else {
        ++failures;
        std::cout << "FAIL " << name << '\n';
    }
}

static bool containsId(const std::vector<Id>& ids, Id id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// =============================================================================================
// Feature 20: query cache
// =============================================================================================

static std::vector<Block> queryFixtureBlocks() {
    return {
        makeBlock(1, 1, 1, L"The momentum of the vehicle"),
        makeBlock(2, 1, 1, L"the momentum"),
        makeBlock(3, 1, 1, L"energy carries forward"),
        makeBlock(4, 1, 1, L"Velocity and momentum notes"),
        makeBlock(5, 1, 1, L"slow velocity measurement"),
        makeBlock(6, 1, 1, L"invoice inv-2024 and inv-2025 total"),
    };
}

static std::vector<ReadingJoin> queryFixtureJoins() {
    return {ReadingJoin{2, 3, ReadingJoinKind::SoftWrap}, ReadingJoin{3, 4, ReadingJoinKind::Hard}};
}

static std::vector<Block> largeQueryFixtureBlocks() {
    std::vector<Block> blocks = queryFixtureBlocks();
    for (int i = 0; i < 32; ++i) {
        blocks.push_back(makeBlock(20 + static_cast<Id>(i), 1, 1,
                                   L"lorem ipsum dolor sit amet filler line " +
                                       std::to_wstring(100 + i)));
    }
    return blocks;
}

// Fresh linear reference built from the existing DocumentIndex (blocks + reading joins).
static std::vector<Hit> freshLinearReference(const std::vector<Block>& blocks,
                                             const std::vector<ReadingJoin>& joins,
                                             const std::wstring& query) {
    DocumentIndex index(blocks, joins);
    std::vector<Hit> hits = index.find(query);
    sortHitsCanonical(hits, blocks);
    return hits;
}

// Fresh linear reference for arbitrary normalization options (no reading joins).
static std::vector<Hit> freshLinearWithOptions(const std::vector<Block>& blocks,
                                               const NormalizationOptions& options,
                                               const std::wstring& query) {
    std::vector<Block> transformed;
    for (auto block : blocks) {
        block.normalized = normalizeWithOptions(block.original, options);
        transformed.push_back(std::move(block));
    }
    const std::wstring needle = normalizeWithOptions(query, options);
    std::vector<Hit> hits;
    if (needle.empty()) return hits;
    for (const auto& block : transformed) {
        std::size_t pos = 0;
        while ((pos = block.normalized.find(needle, pos)) != std::wstring::npos) {
            hits.push_back(Hit{block.id, block.revision, static_cast<std::uint32_t>(pos),
                               static_cast<std::uint32_t>(pos + needle.size())});
            pos += needle.size();
        }
    }
    sortHitsCanonical(hits, blocks);
    return hits;
}

static bool hasCrossingHit(const std::vector<Hit>& hits, Id block, std::uint32_t begin,
                           std::uint32_t end) {
    for (const auto& hit : hits)
        if (hit.block == block && hit.begin == begin && hit.end == end) return true;
    return false;
}

static void testQueryCacheTypingScenario() {
    std::cout << "-- feature 20: frozen fixture typing scenario --\n";
    const auto blocks = queryFixtureBlocks();
    const auto joins = queryFixtureJoins();
    QueryCache cache;
    cache.setBlocks(blocks, joins);
    const std::uint64_t indexingJobs = cache.ocrJobs();
    check(indexingJobs == blocks.size(), "initial indexing counts one OCR job per fixture block");
    check(!cache.trigramIndexReady(), "small document stays on the linear scan path");

    const std::wstring typed = L"momentum";
    bool allPrefixesMatched = true;
    bool ocrStableWhileTyping = true;
    for (std::size_t i = 1; i <= typed.size(); ++i) {
        const auto outcome = cache.setLiteralQuery(typed.substr(0, i));
        if (outcome.hits != freshLinearReference(blocks, joins, typed.substr(0, i)))
            allPrefixesMatched = false;
        if (cache.ocrJobs() != indexingJobs) ocrStableWhileTyping = false;
    }
    check(allPrefixesMatched, "every typed prefix of 'momentum' equals a fresh linear search");
    check(ocrStableWhileTyping, "typing 'momentum' triggers zero additional OCR jobs");

    const auto momentum = cache.setLiteralQuery(L"momentum");
    check(momentum.hits.size() == 3, "'momentum' finds three occurrences across blocks");
    check(momentum.hits == freshLinearReference(blocks, joins, L"momentum"),
          "'momentum' results equal fresh linear search");
    const auto crossingPhrase = cache.setLiteralQuery(L"momentum energy");
    check(crossingPhrase.hits.size() == 1 && hasCrossingHit(crossingPhrase.hits, 2, 4, 19),
          "boundary-spanning phrase 'momentum energy' is owned by the first block");
    check(crossingPhrase.hits == freshLinearReference(blocks, joins, L"momentum energy"),
          "boundary-spanning phrase results equal fresh linear search");

    const auto erased = cache.setLiteralQuery(L"");
    check(erased.hits.empty() && erased.path == QueryPath::None,
          "erasing the query clears hit lists without scanning");
    check(cache.ocrJobs() == indexingJobs, "erasing triggers zero OCR jobs");

    const std::wstring second = L"velocity";
    bool velocityMatched = true;
    for (std::size_t i = 1; i <= second.size(); ++i) {
        const auto outcome = cache.setLiteralQuery(second.substr(0, i));
        if (outcome.hits != freshLinearReference(blocks, joins, second.substr(0, i)))
            velocityMatched = false;
        if (cache.ocrJobs() != indexingJobs) ocrStableWhileTyping = false;
    }
    check(velocityMatched, "typed 'velocity' prefixes equal fresh linear search at every step");
    check(cache.ocrJobs() == indexingJobs,
          "zero additional OCR jobs attributable to typing 'momentum', erase, 'velocity'");
    const auto velocity = cache.setLiteralQuery(L"velocity");
    check(velocity.hits.size() == 2 && velocity.hits ==
          freshLinearReference(blocks, joins, L"velocity"),
          "'velocity' finds the two fixture occurrences matching linear search");
    check(cache.queryEditCount() == 8 + 1 + 1 + 1 + 8 + 1,
          "query edits invalidate hit lists without capture");
    check(cache.linearScanCount() > 0 && cache.trigramQueryCount() == 0,
          "short/small queries used the linear scan path");
}

static void testQueryCacheTrigramNarrowingAndRestore() {
    std::cout << "-- feature 20: trigram index, prefix narrowing, backspace restore --\n";
    const auto blocks = largeQueryFixtureBlocks();
    const auto joins = queryFixtureJoins();
    QueryCacheConfig config;
    config.trigramThresholdChars = 300;
    QueryCache cache;
    cache.setConfig(config);
    cache.setBlocks(blocks, joins);
    check(cache.trigramIndexReady(), "large document builds the overlapping trigram index");
    check(cache.trigramCount() > 0, "trigram index has postings");

    const std::uint64_t indexingJobs = cache.ocrJobs();
    const auto direct = cache.setLiteralQuery(L"momentum");
    check(direct.path == QueryPath::Trigram && direct.usedTrigramIndex,
          "first >=3-char literal query uses the trigram candidate path");
    check(direct.candidateUnits < direct.unitCount,
          "trigram candidate list is shorter than all units");
    check(direct.hits == freshLinearReference(blocks, joins, L"momentum"),
          "trigram verified results equal fresh linear search");
    const auto directCrossing = cache.setLiteralQuery(L"momentum energy");
    check(directCrossing.hits == freshLinearReference(blocks, joins, L"momentum energy") &&
              hasCrossingHit(directCrossing.hits, 2, 4, 19),
          "trigram candidates include the boundary-spanning chain unit");

    // Typed extension narrows candidates at each step, including boundary-spanning hits.
    bool narrowingMatched = true;
    bool crossingDiscoveredWhileExtending = false;
    const std::wstring typed = L"momentum";
    for (std::size_t i = 1; i <= typed.size(); ++i) {
        const std::wstring prefix = typed.substr(0, i);
        const auto outcome = cache.setLiteralQuery(prefix);
        if (outcome.hits != freshLinearReference(blocks, joins, prefix)) narrowingMatched = false;
        if (prefix == L"momentu") {
            check(outcome.path == QueryPath::Narrowed && outcome.narrowedFromPrefix,
                  "prefix extension of an earlier literal narrows the candidate list");
            check(outcome.candidateUnits <= direct.candidateUnits,
                  "narrowed candidate list is no larger than the fresh trigram list");
        }
        if (prefix == L"momentum") {
            check(outcome.path == QueryPath::Restored,
                  "retyping an already-cached prefix restores its hit list");
        }
    }
    const std::wstring phrase = L"momentum energy";
    for (std::size_t i = typed.size() + 1; i <= phrase.size(); ++i) {
        const std::wstring prefix = phrase.substr(0, i);
        const auto outcome = cache.setLiteralQuery(prefix);
        if (outcome.hits != freshLinearReference(blocks, joins, prefix)) narrowingMatched = false;
        if (prefix == L"momentum e") {
            crossingDiscoveredWhileExtending = hasCrossingHit(outcome.hits, 2, 4, 14) &&
                                               outcome.path == QueryPath::Narrowed;
            check(outcome.narrowedFromPrefix && outcome.candidateUnits < outcome.unitCount,
                  "extending into a boundary-spanning phrase narrows candidates");
        }
        if (prefix == phrase) {
            check(outcome.path == QueryPath::Restored &&
                      hasCrossingHit(outcome.hits, 2, 4, 19),
                  "cached boundary-spanning extension keeps the crossing hit");
        }
    }
    check(narrowingMatched, "every narrowed prefix result equals fresh linear search");
    check(crossingDiscoveredWhileExtending,
          "boundary-spanning hit appears while extending 'momentum' toward 'momentum energy'");
    check(cache.narrowedCount() > 0, "narrowed queries were recorded");

    const auto shortQuery = cache.setLiteralQuery(L"ve");
    check(shortQuery.path == QueryPath::ShortLinear && !shortQuery.usedTrigramIndex,
          "queries under three characters use the separate scan path");
    check(shortQuery.hits == freshLinearReference(blocks, joins, L"ve"),
          "short query results equal fresh linear search");

    // Backspace restores the cached earlier hit list while block revisions still match.
    const auto restored = cache.setLiteralQuery(L"momentu");
    check(restored.path == QueryPath::Restored, "backspace restores a cached earlier result set");
    check(restored.hits == freshLinearReference(blocks, joins, L"momentu"),
          "restored hit list matches fresh linear search with unchanged revisions");
    const auto restored2 = cache.setLiteralQuery(L"moment");
    check(restored2.path == QueryPath::Restored && cache.restoredCount() >= 2,
          "further backspace restores another cached result set");
    check(cache.ocrJobs() == indexingJobs,
          "trigram, narrowing, restore and short queries trigger zero OCR jobs");

    // Revision change invalidates the cached hit list and re-indexes only that block.
    auto updatedBlocks = blocks;
    updatedBlocks[0] = makeBlock(1, 1, 2, L"The fresh momentum of the vehicle");
    check(cache.updateBlock(updatedBlocks[0]), "changed block revision is accepted");
    check(cache.ocrJobs() == indexingJobs + 1, "block revision change is the only OCR job");
    const auto afterEdit = cache.setLiteralQuery(L"momentu");
    check(afterEdit.path != QueryPath::Restored,
          "stale cached result set is not restored after a revision change");
    check(afterEdit.hits == freshLinearReference(updatedBlocks, joins, L"momentu"),
          "post-edit results equal fresh linear search against the new revision");
    const auto fresh = cache.setLiteralQuery(L"fresh");
    check(fresh.hits.size() == 1 && fresh.hits.front().revision == 2 &&
              fresh.hits == freshLinearReference(updatedBlocks, joins, L"fresh"),
          "new block revision text is searchable");
}

static void testQueryCacheOptionsAndRegex() {
    std::cout << "-- feature 20: normalization options cache and regex paths --\n";
    const std::wstring sample = L"  A\tB  Caf\u00E9 ";
    check(normalizeWithOptions(sample, NormalizationOptions{}) == normalize(sample),
          "default normalization options reproduce search.hpp normalize()");
    NormalizationOptions caseSensitive;
    caseSensitive.caseFold = false;
    check(normalizeWithOptions(L"Caf\u00E9 MOMENTUM", caseSensitive) == L"Caf\u00E9 MOMENTUM",
          "case-sensitive option preserves case");
    check(caseSensitive.key() != NormalizationOptions{}.key(),
          "normalization option keys differ by flags");

    const std::vector<Block> blocks = {
        makeBlock(1, 1, 1, L"Caf\u00E9 MOMENTUM notes"),
        makeBlock(2, 1, 1, L"momentum in lower case"),
    };
    QueryCache cache;
    cache.setBlocks(blocks);
    const std::uint64_t indexingJobs = cache.ocrJobs();
    const auto lower = cache.setLiteralQuery(L"momentum");
    check(lower.hits == freshLinearWithOptions(blocks, NormalizationOptions{}, L"momentum") &&
              lower.hits.size() == 2,
          "default options find both case-folded blocks");
    const std::uint64_t missesAfterDefault = cache.normalizedCacheMisses();

    cache.setNormalizationOptions(caseSensitive);
    const auto lowerMiss = cache.setLiteralQuery(L"momentum");
    check(lowerMiss.hits == freshLinearWithOptions(blocks, caseSensitive, L"momentum") &&
              lowerMiss.hits.size() == 1 && lowerMiss.hits.front().block == 2,
          "case-sensitive query re-normalizes cached blocks without OCR");
    const auto upperHit = cache.setLiteralQuery(L"MOMENTUM");
    check(upperHit.hits.size() == 1 && upperHit.hits.front().block == 1,
          "case-sensitive query distinguishes block spelling");
    check(cache.normalizedCacheMisses() > missesAfterDefault,
          "normalized text cache misses for the new option set");
    const std::size_t cacheSizeWithTwoOptionSets = cache.normalizedCacheSize();
    check(cacheSizeWithTwoOptionSets >= 4,
          "per-block cache holds entries keyed by revision and option set");

    const std::uint64_t hitsBefore = cache.normalizedCacheHits();
    cache.setNormalizationOptions(NormalizationOptions{});
    const auto reused = cache.setLiteralQuery(L"momentum");
    check(reused.hits == lower.hits && cache.normalizedCacheHits() > hitsBefore,
          "switching options back reuses cached normalized text");
    check(cache.ocrJobs() == indexingJobs, "option changes and query edits never run OCR");

    // Regex: required literal drives the trigram path; others use a separate scan.
    const auto largeBlocks = largeQueryFixtureBlocks();
    const auto joins = queryFixtureJoins();
    QueryCacheConfig config;
    config.trigramThresholdChars = 300;
    QueryCache regexCache;
    regexCache.setConfig(config);
    regexCache.setBlocks(largeBlocks, joins);
    const auto inv = regexCache.setQuery(L"inv-[0-9]{4}", QueryMode::Regex);
    check(inv.valid && inv.path == QueryPath::RegexTrigram && inv.usedTrigramIndex,
          "regex with a required literal run uses the trigram candidate path");
    check(inv.hits.size() == 2 && inv.hits[0].block == 6 && inv.hits[1].block == 6,
          "regex 'inv-[0-9]{4}' finds both invoice identifiers");
    check(inv.hits[0].begin == 8 && inv.hits[0].end == 16 && inv.hits[1].begin == 21 &&
              inv.hits[1].end == 29,
          "regex hit spans are correct in normalized coordinates");

    const auto classes = regexCache.setQuery(L"[a-z]{4}", QueryMode::Regex);
    check(classes.valid && classes.path == QueryPath::RegexLinear && !classes.usedTrigramIndex,
          "regex without a required literal uses the separate full scan path");
    check(!classes.hits.empty(), "character-class regex still finds matches");
    const auto digits = regexCache.setQuery(L"\\d+", QueryMode::Regex);
    check(digits.valid && digits.path == QueryPath::RegexLinear && !digits.hits.empty(),
          "digit-run regex uses the full scan and finds matches");
    const auto alternation = regexCache.setQuery(L"(velocity|momentum)", QueryMode::Regex);
    check(alternation.valid && alternation.path == QueryPath::RegexLinear,
          "alternation is conservatively treated as having no required literal");
    check(!alternation.hits.empty(), "alternation regex returns matches");

    const auto invalid = regexCache.setQuery(L"(", QueryMode::Regex);
    check(!invalid.valid && invalid.path == QueryPath::Invalid && invalid.hits.empty(),
          "invalid regex is reported inline without throwing");
    const auto zeroLength = regexCache.setQuery(L"a*", QueryMode::Regex);
    check(zeroLength.valid, "zero-length-capable regex still terminates and validates");
    const auto emptyPattern = regexCache.setQuery(L"", QueryMode::Regex);
    check(!emptyPattern.valid && emptyPattern.hits.empty(), "empty regex pattern is invalid");

    const auto literalAfterRegex = regexCache.setLiteralQuery(L"velocity");
    check(literalAfterRegex.path != QueryPath::Narrowed &&
              literalAfterRegex.hits == freshLinearReference(largeBlocks, joins, L"velocity"),
          "literal query after regex does not narrow from regex state");
}

// =============================================================================================
// Feature 19: manual scrolling fed into alignment
// =============================================================================================

namespace manual_fixture {
constexpr int kFrameW = 120;
constexpr int kFrameH = 192;
constexpr int kRowH = 32;
constexpr int kPageH = 96;

void setPixel(std::vector<unsigned char>& pixels, int x, int y, int luma) {
    if (x < 0 || y < 0 || x >= kFrameW || y >= kFrameH) return;
    const std::size_t at = (static_cast<std::size_t>(y) * kFrameW + x) * 4;
    pixels[at] = pixels[at + 1] = pixels[at + 2] = static_cast<unsigned char>(luma);
    pixels[at + 3] = 255;
}

void fillRect(std::vector<unsigned char>& pixels, int x0, int y0, int w, int h, int luma) {
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) setPixel(pixels, x, y, luma);
}

// Every document row carries a unique 16-bit block pattern (odd multiplier is a bijection mod
// 2^16), so frames from different rows can never accidentally align with one another.
void buildFrame(std::int64_t offset, std::vector<unsigned char>& pixels) {
    pixels.assign(static_cast<std::size_t>(kFrameW) * kFrameH * 4, 255);
    for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
    const int firstRow = std::max(0, int(offset / kRowH) - 1);
    const int lastRow = int((offset + kFrameH) / kRowH) + 1;
    for (int row = firstRow; row <= lastRow; ++row) {
        const int y = row * kRowH - int(offset);
        if (y < 0 || y + 14 > kFrameH) continue;
        const unsigned pattern = (static_cast<unsigned>(row) * 40503u + 12345u) & 0xFFFFu;
        for (int bit = 0; bit < 16; ++bit) {
            if ((pattern & (1u << bit)) == 0) continue;
            fillRect(pixels, 4 + bit * 7, y, 5, 14, 0);
        }
    }
}

ScrollSample makeSample(std::vector<unsigned char>& storage, Id pane, std::int64_t offset,
                        const std::vector<std::pair<int, std::wstring>>& pageLines,
                        bool telemetry) {
    buildFrame(offset, storage);
    ScrollSample sample;
    sample.pane = pane;
    sample.frame = FrameBuffer{storage.data(), kFrameW, kFrameH, kFrameW * 4};
    sample.area = PanelArea{0, 0, kFrameW, kFrameH};
    if (telemetry) sample.telemetryOffset = offset;
    for (const auto& [page, text] : pageLines) {
        const int y = (page - 1) * kPageH + 16 - int(offset);
        sample.lines.push_back(ObservedLine{text, y, 12});
    }
    return sample;
}

std::wstring pageText(int page) {
    if (page == 3) return L"momentum appears on page three";
    if (page == 50) return L"page fifty confidential";
    return L"filler text page " + std::to_wstring(page);
}
}  // namespace manual_fixture

static void testManualScrollTenPagesThenDragToPage50() {
    std::cout << "-- feature 19: ten pages, drag to page 50, page 3 still discoverable --\n";
    using namespace manual_fixture;
    ManualScrollTracker tracker;
    tracker.setPane(1);

    // Read ten pages normally: viewport shows two 96px pages, step 96px (overlap 96px).
    {
        std::vector<unsigned char> pixels;
        ScrollSample beginSample =
            makeSample(pixels, 1, 0, {{1, pageText(1)}, {2, pageText(2)}}, true);
        check(tracker.begin(beginSample, 0) == ManualSampleResult::Accepted,
              "initial anchor sample accepted at document offset 0");
    }
    bool autoStepsAccepted = true;
    for (int step = 1; step <= 8; ++step) {
        const std::int64_t offset = std::int64_t(step) * kPageH;
        const int newPage = step + 2;  // offsets 96..768 reveal pages 3..10
        tracker.expectAutomaticMove(1, SearchDirection::Down, kPageH);
        std::vector<unsigned char> pixels;
        ScrollSample sample =
            makeSample(pixels, 1, offset, {{newPage, pageText(newPage)}}, true);
        if (tracker.submitAutomaticSample(sample) != ManualSampleResult::Accepted)
            autoStepsAccepted = false;
    }
    check(autoStepsAccepted, "automatic alignment accepted eight overlapping moves");
    check(tracker.offset() == 8 * kPageH, "tracker offset is at page 9/10 view (768)");
    check(tracker.coverage().verifiedIntervals().size() == 1 &&
              tracker.coverage().verifiedIntervals().front() == CoverageInterval{0, 960},
          "ten normally read pages form one contiguous verified interval [0,960)");
    check(tracker.coverage().isCovered(192, 288), "page 3 extent is verified");
    check(tracker.find(L"momentum").size() == 1,
          "word seen on page 3 is indexed after normal reading");
    check(tracker.find(L"momentum").front().documentTop >= 192 &&
              tracker.find(L"momentum").front().documentBottom <= 288,
          "page 3 match carries page 3 document coordinates");

    // Expected scanner movement must agree with observed pane and direction.
    const std::size_t linesBeforeReject = tracker.lines().size();
    tracker.expectAutomaticMove(1, SearchDirection::Up, kPageH);
    {
        std::vector<unsigned char> pixels;
        ScrollSample sample = makeSample(pixels, 1, 864, {}, true);  // observed dy = +96
        check(tracker.submitAutomaticSample(sample) == ManualSampleResult::RejectedDirection,
              "automatic sample moving opposite to expected direction is rejected");
    }
    check(tracker.offset() == 8 * kPageH && tracker.lines().size() == linesBeforeReject,
          "rejected direction does not move the anchor or extend the document");
    check(tracker.rejectedMoveCount() == 1 && tracker.requiresReacquisition(),
          "direction mismatch records rejection and requires reacquisition");

    tracker.expectAutomaticMove(1, SearchDirection::Down, kPageH);
    {
        std::vector<unsigned char> pixels;
        ScrollSample sample = makeSample(pixels, 2, 864, {}, true);  // wrong pane
        check(tracker.submitAutomaticSample(sample) == ManualSampleResult::RejectedPane,
              "automatic sample on a different pane is rejected");
    }
    check(tracker.offset() == 8 * kPageH && tracker.lines().size() == linesBeforeReject,
          "rejected pane leaves anchor and document unchanged");

    // Manual motion cancels automatic movement first (through ScanController too).
    ScanController controller;
    const TargetGate gate{true, true, true, true, 1};
    check(controller.prepare(1, gate, 0), "controller prepared for manual-cancel wiring");
    StableSample initialSample;
    initialSample.visibleBegin = 0;
    initialSample.visibleEnd = 800;
    check(controller.observe(initialSample) && controller.state() == ScanState::Advance,
          "controller reaches Advance state");
    auto request = controller.advance();
    check(request.has_value() && controller.pendingRequest().has_value(),
          "controller has one outstanding automatic movement");
    tracker.attachController(&controller);
    tracker.expectAutomaticMove(1, SearchDirection::Down, kPageH);
    {
        std::vector<unsigned char> pixels;
        ScrollSample sample = makeSample(pixels, 1, 864, {}, true);
        check(tracker.queueManualSample(sample, 1), "manual sample on target pane is queued");
    }
    check(!tracker.expectedMoveActive() && tracker.cancelledAutomaticMoveCount() == 1,
          "manual motion cancelled the expected automatic movement first");
    check(controller.state() == ScanState::Finished &&
              controller.stopReason() == ScanStopReason::ManualInterference,
          "attached scan controller stopped with ManualInterference");
    check(request.has_value() && controller.lastInvalidatedRequest() == request->id &&
              controller.invalidatedRequestCount() == 1,
          "pending automatic request was invalidated by manual motion");
    tracker.dropPending();

    // Unrelated wheel on another pane never extends this document.
    const std::size_t linesBeforeOther = tracker.lines().size();
    const std::int64_t offsetBeforeOther = tracker.offset();
    {
        std::vector<unsigned char> pixels;
        ScrollSample other = makeSample(pixels, 2, 1056, {{51, L"other pane text"}}, true);
        check(!tracker.queueManualSample(other, 2), "wheel sample on another pane is ignored");
    }
    check(tracker.lines().size() == linesBeforeOther && tracker.offset() == offsetBeforeOther &&
              !tracker.hasPending() && tracker.coverage().verifiedIntervals().size() == 1,
          "unrelated pane sample did not extend the document or change coverage");
    check(tracker.ignoredOtherPaneCount() == 1, "ignored unrelated-pane event is counted");

    // Debounced drag burst: only anchor + newest pending survive; intermediates dropped.
    {
        std::vector<unsigned char> pixels;
        ScrollSample s1 = makeSample(pixels, 1, 960, {{11, pageText(11)}}, true);
        check(tracker.queueManualSample(s1, 3), "first drag burst sample queued");
    }
    {
        std::vector<unsigned char> pixels;
        ScrollSample s2 = makeSample(pixels, 1, 2016, {{22, pageText(22)}}, true);
        check(tracker.queueManualSample(s2, 4), "second drag burst sample replaces pending");
    }
    {
        std::vector<unsigned char> pixels;
        ScrollSample s3 = makeSample(pixels, 1, 4704, {{50, pageText(50)}}, true);
        check(tracker.queueManualSample(s3, 5), "newest drag burst sample retained");
    }
    check(tracker.droppedSamples() == 2 && tracker.hasPending(),
          "burst dropped intermediate samples and kept only the newest pending frame");

    const ManualSampleResult drag = tracker.flushPending();
    check(drag == ManualSampleResult::AcceptedWithGap,
          "large drag with no overlap is accepted using telemetry and records a gap");
    check(tracker.offset() == 4704, "dragged view positioned at page 50 (offset 4704)");
    check(tracker.gapsRecorded() == 1, "one gap recorded for the unverified middle interval");
    const auto gaps = tracker.coverage().explicitGaps();
    check(gaps.size() == 1 && gaps.front().begin == 960 && gaps.front().end == 4704,
          "gap spans exactly pages 11-49 ([960,4704))");
    bool pages11to49Unknown = true;
    for (int page = 11; page <= 49; ++page) {
        if (tracker.coverage().isCovered((page - 1) * kPageH, page * kPageH))
            pages11to49Unknown = false;
    }
    check(pages11to49Unknown, "pages 11-49 remain unknown after the drag");
    check(tracker.coverage().isCovered(4704, 4800), "page 50 is verified after the drag");
    check(tracker.find(L"momentum").size() == 1 &&
              tracker.find(L"momentum").front().documentTop >= 192 &&
              tracker.find(L"momentum").front().documentTop < 288,
          "word seen on page 3 remains discoverable after dragging to page 50");
    check(tracker.find(L"page fifty").size() == 1 &&
              tracker.find(L"page fifty").front().documentTop == 4720,
          "page 50 text indexed at its document position");

    // Overlapping manual sample still goes through the same alignment path.
    {
        std::vector<unsigned char> pixels;
        ScrollSample down = makeSample(pixels, 1, 4800, {{51, pageText(51)}}, true);
        tracker.queueManualSample(down, 6);
    }
    check(tracker.flushPending() == ManualSampleResult::Accepted,
          "manual sample with real overlap is accepted by alignment");
    check(tracker.offset() == 4800 && tracker.gapsRecorded() == 1 &&
              tracker.coverage().isCovered(4800, 4992),
          "overlapping manual sample extends verified coverage without a new gap");
    {
        std::vector<unsigned char> pixels;
        ScrollSample up = makeSample(pixels, 1, 4704, {}, true);
        tracker.queueManualSample(up, 7);
    }
    check(tracker.flushPending() == ManualSampleResult::Accepted && tracker.offset() == 4704,
          "manual upward scroll aligns with negative displacement");

    // Overlap failure without telemetry cannot invent a position or extend coverage.
    const std::size_t linesBeforeUnpositioned = tracker.lines().size();
    {
        std::vector<unsigned char> pixels;
        ScrollSample jump = makeSample(pixels, 1, 4992, {{52, L"unpositioned page"}}, false);
        tracker.queueManualSample(jump, 8);
    }
    check(tracker.flushPending() == ManualSampleResult::UnpositionedNoOverlap,
          "no-overlap manual sample without telemetry is left unpositioned");
    check(tracker.offset() == 4704 && tracker.lines().size() == linesBeforeUnpositioned &&
              tracker.gapsRecorded() == 1,
          "unpositioned sample neither moves anchor nor extends document or gaps");

    // Erase after moving straight back to the matched page still serves cached content.
    check(tracker.find(L"momentum").size() == 1,
          "page 3 word stays discoverable after all manual movement");
}

// =============================================================================================
// Feature 21: change detection beyond scrolling
// =============================================================================================

namespace change_fixture {
constexpr int kWinW = 480;
constexpr int kWinH = 300;
constexpr int kPaneW = 400;
constexpr int kPaneH = 240;

struct Canvas {
    std::vector<unsigned char> pixels;
    Canvas() : pixels(static_cast<std::size_t>(kWinW) * kWinH * 4, 255) {
        for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
    }
    void set(int x, int y, int luma) {
        if (x < 0 || y < 0 || x >= kWinW || y >= kWinH) return;
        const std::size_t at = (static_cast<std::size_t>(y) * kWinW + x) * 4;
        pixels[at] = pixels[at + 1] = pixels[at + 2] = static_cast<unsigned char>(luma);
        pixels[at + 3] = 255;
    }
    void fill(int x, int y, int w, int h, int luma) {
        for (int yy = y; yy < y + h; ++yy)
            for (int xx = x; xx < x + w; ++xx) set(xx, yy, luma);
    }
    FrameBuffer view() {
        return FrameBuffer{pixels.data(), kWinW, kWinH, kWinW * 4};
    }
};

void drawDocument(Canvas& c) {
    // Top bar partly under the search-bar overlay.
    c.fill(90, 8, 150, 14, 0);
    // Invoice digit row: ring-shaped digits.
    for (int i = 0; i < 12; ++i) {
        const int x = 20 + i * 30;
        c.fill(x, 40, 16, 14, 0);
        c.fill(x + 4, 43, 8, 8, 255);
    }
    // Second row of darker bars, staying left of the caret lane.
    for (int i = 0; i < 8; ++i) c.fill(20 + i * 18, 84, 12, 12, 0);
    // Bottom bar partly under overlay position A.
    c.fill(90, 200, 150, 12, 0);
}

void changeDigit(Canvas& c, int index) {
    const int x = 20 + index * 30;
    c.fill(x, 40, 16, 14, 255);
    c.fill(x + 6, 42, 4, 10, 0);
    c.fill(x + 4, 50, 8, 2, 0);
}

void modifyHiddenBar(Canvas& c) {
    c.fill(120, 202, 60, 8, 255);  // inside overlay A's rect
}

void drawSidebar(Canvas& c, int variant) {
    const int luma = 30 + (variant * 53) % 200;
    c.fill(kPaneW, 0, kWinW - kPaneW, kWinH, luma);
    for (int i = 0; i < 6; ++i)
        c.fill(kPaneW + 6, 20 + i * 30 + (variant * 7) % 10, 60, 8, (luma + 100) % 256);
}

void drawOverlay(Canvas& c, const PanelArea& rect, int luma = 150) {
    c.fill(rect.x, rect.y, rect.width, rect.height, luma);
    for (int i = 0; i < 5; ++i) c.fill(rect.x + 6 + i * 20, rect.y + 6, 12, 12, 20);
}

OverlayRects overlayA() { return OverlayRects{{PanelArea{100, 196, 120, 24}}}; }
OverlayRects overlayB() { return OverlayRects{{PanelArea{100, 128, 120, 24}}}; }

bool anyRegionIntersects(const std::vector<PanelArea>& regions, const PanelArea& rect) {
    for (const auto& region : regions)
        if (change_detect_detail::intersects(region, rect)) return true;
    return false;
}

bool anyRegionContains(const std::vector<PanelArea>& regions, int x, int y) {
    for (const auto& region : regions)
        if (change_detect_detail::contains(region, x, y)) return true;
    return false;
}

// Fake OCR over clean read regions: a tile that intersects the overlay would emit the overlay
// word if it were ever read.
int overlayOccurrencesInReadRegions(const std::vector<PanelArea>& regions,
                                    const OverlayRects& overlays) {
    int occurrences = 0;
    for (const auto& region : regions)
        if (anyRegionIntersects(overlays.rects, region)) ++occurrences;
    return occurrences;
}
}  // namespace change_fixture

static void testChangeDetectDigitCaretSidebarOverlay() {
    std::cout << "-- feature 21: invoice digit, caret blink, animated sidebar, moved search bar --\n";
    using namespace change_fixture;
    const PanelArea pane{0, 0, kPaneW, kPaneH};

    // --- one invoice digit change: tiny whole-screen diff, strong localized contrast ---
    ChangeDetector digitDetector;
    digitDetector.setSearchActive(true);
    digitDetector.setPane(1, pane);
    {
        Canvas baseline;
        drawDocument(baseline);
        drawOverlay(baseline, overlayA().rects.front());
        digitDetector.setBaseline(baseline.view(), overlayA());
    }
    const bool n1 = digitDetector.notify(ChangeNotificationSource::ProviderText, 1000);
    const bool n2 = digitDetector.notify(ChangeNotificationSource::ProviderStructure, 1005);
    const bool n3 = digitDetector.notify(ChangeNotificationSource::ProviderText, 1010);
    check(n1 && n2 && n3, "provider text/structure notifications schedule checks");
    check(!digitDetector.checkDue(1039) && digitDetector.checkDue(1040),
          "burst coalesces to one check at first notification + coalesce delay");
    Canvas digitFrame;
    drawDocument(digitFrame);
    drawOverlay(digitFrame, overlayA().rects.front());
    changeDigit(digitFrame, 3);
    const auto digitResult = digitDetector.poll(digitFrame.view(), overlayA(), 1040);
    check(digitResult.has_value() && digitResult->ran && digitResult->refresh,
          "single changed invoice digit triggers a refresh");
    check(digitResult->kind == ChangeCheckKind::ContentChange, "change classified as content change");
    check(digitResult->updateDelayMs == 40 &&
              digitResult->updateDelayMs <= digitDetector.policy().maxUpdateDelayMs,
          "update delay is 40ms within the 60ms budget");
    check(digitResult->coalescedNotifications == 2, "three notifications coalesced into one check");
    check(digitResult->changedFraction < 0.005 && digitResult->meanDiff < 1.0,
          "whole-screen changed area and mean difference are tiny");
    check(digitResult->maxLocalizedContrast >= 200.0 && digitResult->significantTiles == 1,
          "localized tile contrast is high even though whole-screen diff is tiny");
    check(anyRegionContains(digitResult->readRegions, 110, 44),
          "changed tile containing the digit is scheduled for reading");
    check(!digitDetector.poll(digitFrame.view(), overlayA(), 1100).has_value(),
          "consumed check is not run twice");
    check(digitDetector.checkCount() == 1 && digitDetector.refreshCount() == 1,
          "detector counters record one check and one refresh");

    // Visual sample low-rate throttling and inactive search.
    check(digitDetector.notify(ChangeNotificationSource::VisualSample, 2000),
          "first low-rate visual sample schedules a check");
    const auto idle = digitDetector.poll(digitFrame.view(), overlayA(), 2040);
    check(idle.has_value() && !idle->refresh, "unchanged visual sample causes no refresh");
    check(!digitDetector.notify(ChangeNotificationSource::VisualSample, 2100) &&
              digitDetector.throttledVisualSampleCount() == 1,
          "visual sample inside the low-rate interval is throttled");
    check(digitDetector.notify(ChangeNotificationSource::VisualSample, 2300),
          "visual sample after the interval schedules a check");
    const auto idle2 = digitDetector.poll(digitFrame.view(), overlayA(), 2340);
    check(idle2.has_value() && !idle2->refresh, "second unchanged visual sample causes no refresh");
    digitDetector.setSearchActive(false);
    check(!digitDetector.notify(ChangeNotificationSource::ProviderText, 3000) &&
              digitDetector.ignoredNotificationCount() == 1,
          "notifications while search is inactive are ignored");

    // --- caret blink ---
    ChangeDetector caretDetector;
    caretDetector.setSearchActive(true);
    caretDetector.setPane(1, pane);
    {
        Canvas baseline;
        drawDocument(baseline);
        drawOverlay(baseline, overlayA().rects.front());
        caretDetector.setBaseline(baseline.view(), overlayA());
    }
    caretDetector.notify(ChangeNotificationSource::VisualSample, 500);
    Canvas caretOn;
    drawDocument(caretOn);
    drawOverlay(caretOn, overlayA().rects.front());
    caretOn.fill(300, 70, 2, 16, 0);
    const auto caretOnResult = caretDetector.poll(caretOn.view(), overlayA(), 540);
    check(caretOnResult.has_value() && caretOnResult->caretOnly && !caretOnResult->refresh &&
              caretOnResult->kind == ChangeCheckKind::CaretOnly,
          "blinking caret on is classified as caret and does not refresh");
    caretDetector.notify(ChangeNotificationSource::VisualSample, 900);
    Canvas caretOff;
    drawDocument(caretOff);
    drawOverlay(caretOff, overlayA().rects.front());
    const auto caretOffResult = caretDetector.poll(caretOff.view(), overlayA(), 940);
    check(caretOffResult.has_value() && caretOffResult->caretOnly && !caretOffResult->refresh,
          "blinking caret off is also ignored");
    check(caretDetector.refreshCount() == 0 && caretOnResult->changedBoundingWidth == 2,
          "caret blink produces zero refreshes");

    // --- animated sidebar ---
    ChangeDetector sidebarDetector;
    sidebarDetector.setSearchActive(true);
    sidebarDetector.setPane(1, pane);
    {
        Canvas baseline;
        drawDocument(baseline);
        drawOverlay(baseline, overlayA().rects.front());
        drawSidebar(baseline, 0);
        sidebarDetector.setBaseline(baseline.view(), overlayA());
    }
    sidebarDetector.notify(ChangeNotificationSource::ProviderStructure, 100);
    Canvas sidebarFrame;
    drawDocument(sidebarFrame);
    drawOverlay(sidebarFrame, overlayA().rects.front());
    drawSidebar(sidebarFrame, 3);
    const auto sidebarResult = sidebarDetector.poll(sidebarFrame.view(), overlayA(), 140);
    check(sidebarResult.has_value() && !sidebarResult->refresh &&
              sidebarResult->changedPixels == 0 &&
              sidebarResult->comparedPixels == kPaneW * kPaneH - 120 * 24,
          "animated sidebar outside the active pane is never compared");
    check(sidebarDetector.refreshCount() == 0, "animated sidebar produces zero false refreshes");

    // --- move the search bar (overlay) ---
    ChangeDetector overlayDetector;
    overlayDetector.setSearchActive(true);
    overlayDetector.setPane(1, pane);
    {
        Canvas baseline;
        drawDocument(baseline);
        drawOverlay(baseline, overlayA().rects.front());
        overlayDetector.setBaseline(baseline.view(), overlayA());
    }
    overlayDetector.notify(ChangeNotificationSource::Geometry, 700);
    Canvas movedBar;
    drawDocument(movedBar);
    drawOverlay(movedBar, overlayB().rects.front());
    const auto movedResult = overlayDetector.poll(movedBar.view(), overlayB(), 740);
    check(movedResult.has_value() && !movedResult->refresh &&
              movedResult->changedPixels == 0,
          "moving the search bar does not refresh or report changed pixels");
    check(movedResult->cleanSampleRequired && movedResult->cleanSampleTiles > 0 &&
              movedResult->kind == ChangeCheckKind::CleanSampleOnly,
          "uncovered search-bar area requests a clean sample");
    check(!movedResult->occludedTreatedAsDeleted, "occluded area is never treated as deleted");
    check(!anyRegionIntersects(movedResult->readRegions, overlayB().rects.front()) &&
              movedResult->occludedTiles > 0,
          "current overlay tiles are excluded from read regions");
    check(overlayOccurrencesInReadRegions(movedResult->readRegions, overlayB()) == 0,
          "moving the search bar creates zero overlay occurrences");
    check(anyRegionContains(movedResult->readRegions, 105, 200),
          "previously occluded clean area is scheduled for a clean read");

    // --- content changed while occluded is not reported as deletion ---
    ChangeDetector hiddenDetector;
    hiddenDetector.setSearchActive(true);
    hiddenDetector.setPane(1, pane);
    {
        Canvas baseline;
        drawDocument(baseline);
        drawOverlay(baseline, overlayA().rects.front());
        hiddenDetector.setBaseline(baseline.view(), overlayA());
    }
    hiddenDetector.notify(ChangeNotificationSource::ProviderText, 1500);
    Canvas hiddenChange;
    drawDocument(hiddenChange);
    modifyHiddenBar(hiddenChange);
    drawOverlay(hiddenChange, overlayA().rects.front());  // overlay pixels unchanged on top
    const auto hiddenResult = hiddenDetector.poll(hiddenChange.view(), overlayA(), 1540);
    check(hiddenResult.has_value() && !hiddenResult->refresh &&
              hiddenResult->changedPixels == 0 &&
              hiddenResult->occludedTiles > 0,
          "change hidden under a persistent overlay is not treated as deletion");
    hiddenDetector.notify(ChangeNotificationSource::ProviderText, 2000);
    Canvas revealed;
    drawDocument(revealed);
    modifyHiddenBar(revealed);
    drawOverlay(revealed, overlayB().rects.front());
    const auto revealedResult = hiddenDetector.poll(revealed.view(), overlayB(), 2040);
    check(revealedResult.has_value() && !revealedResult->refresh &&
              revealedResult->cleanSampleRequired &&
              !revealedResult->occludedTreatedAsDeleted,
          "newly uncovered changed area needs a clean sample, not a deletion refresh");
}

static void testChangeDetectGeometryAndNoise() {
    std::cout << "-- feature 21: geometry rebaseline and pixel noise --\n";
    using namespace change_fixture;
    const PanelArea pane{0, 0, kPaneW, kPaneH};
    ChangeDetector detector;
    detector.setSearchActive(true);
    detector.setPane(1, pane);
    {
        Canvas baseline;
        drawDocument(baseline);
        drawOverlay(baseline, overlayA().rects.front());
        detector.setBaseline(baseline.view(), overlayA());
    }
    check(detector.notifyGeometry(PanelArea{0, 0, 380, 240}, 900),
          "geometry event schedules a check");
    Canvas frame;
    drawDocument(frame);
    drawOverlay(frame, overlayA().rects.front());
    const auto geometryResult = detector.poll(frame.view(), overlayA(), 940);
    check(geometryResult.has_value() && geometryResult->geometryChanged &&
              geometryResult->kind == ChangeCheckKind::GeometryRebaseline &&
              !geometryResult->refresh,
          "changed pane geometry re-baselines instead of refreshing content");
    check(detector.paneRect().width == 380 && !geometryResult->readRegions.empty(),
          "geometry update stores the new pane rect and schedules a full clean read");

    detector.notifyGeometry(PanelArea{0, 0, 380, 240}, 1200);
    const auto sameGeometry = detector.poll(frame.view(), overlayA(), 1240);
    check(sameGeometry.has_value() && !sameGeometry->geometryChanged &&
              !sameGeometry->refresh && sameGeometry->changedPixels == 0,
          "unchanged geometry on a stable frame causes no refresh");

    // Wide low-amplitude change: wider than a caret but too few pixels to be a document edit.
    ChangeDetector noiseDetector;
    noiseDetector.setSearchActive(true);
    noiseDetector.setPane(1, pane);
    {
        Canvas baseline;
        drawDocument(baseline);
        noiseDetector.setBaseline(baseline.view(), OverlayRects{});
    }
    noiseDetector.notify(ChangeNotificationSource::VisualSample, 100);
    Canvas noiseFrame;
    drawDocument(noiseFrame);
    noiseFrame.fill(300, 120, 5, 1, 0);  // 5 changed pixels, fits in one row
    const auto noiseResult = noiseDetector.poll(noiseFrame.view(), OverlayRects{}, 140);
    check(noiseResult.has_value() && !noiseResult->refresh &&
              noiseResult->kind == ChangeCheckKind::NoiseOnly,
          "tiny low-area pixel speck is classified as noise, not a refresh");
}

// =============================================================================================
// Feature 22: smallest reliable invalidation
// =============================================================================================

static void testInvalidationClassifyAndTranslation() {
    std::cout << "-- feature 22: classification and translation reuse --\n";
    ChangeEvidence evidence;
    check(classifyChange(evidence) == ChangeClass::None, "no evidence classifies as None");
    evidence.textChanged = true;
    check(classifyChange(evidence) == ChangeClass::LocalEdit, "text change classifies as LocalEdit");
    evidence.textChanged = false;
    evidence.layoutChanged = true;
    check(classifyChange(evidence) == ChangeClass::Reflow, "layout change classifies as Reflow");
    evidence.textChanged = true;
    check(classifyChange(evidence) == ChangeClass::Reflow,
          "text plus layout change classifies as Reflow");
    evidence = ChangeEvidence{};
    evidence.translationY = -480;
    check(classifyChange(evidence) == ChangeClass::Translation,
          "pure vertical shift classifies as Translation");
    evidence = ChangeEvidence{};
    evidence.fullReplacement = true;
    check(classifyChange(evidence) == ChangeClass::Replacement,
          "full replacement classifies as Replacement");
    evidence = ChangeEvidence{};
    evidence.previousTargetRevision = 10;
    evidence.newTargetRevision = 11;
    check(classifyChange(evidence) == ChangeClass::Replacement,
          "changed target revision classifies as Replacement");

    const std::vector<Block> blocks = {
        makeBlock(1, 1, 1, L"the kinetic"),
        makeBlock(2, 1, 1, L"energy drives"),
    };
    const std::vector<ReadingJoin> joins = {ReadingJoin{1, 2, ReadingJoinKind::SoftWrap}};
    LiveDocument doc;
    doc.setDocument(10, blocks, joins);
    const auto hitsBefore = doc.find(L"kinetic energy");
    const Id revisionBefore = doc.documentRevision();
    const std::uint64_t ocrBefore = doc.translationCount();
    const auto translation = doc.applyTranslation(1, 0, -480);
    check(translation.kind == ChangeClass::Translation && translation.contentReused &&
              !translation.reindexed,
          "translation reuses content without reindexing");
    check(translation.appliedDy == -480 && translation.paneShiftY == -480 &&
              translation.blocksReused == 2,
          "translation updates the pane transform and reuses both blocks");
    check(doc.documentRevision() == revisionBefore && doc.translationCount() == ocrBefore + 1,
          "translation leaves the indexed document revision untouched");
    check(doc.find(L"kinetic energy") == hitsBefore && !hitsBefore.empty(),
          "translated document returns identical hits");
    const auto second = doc.applyTranslation(1, 5, 10);
    check(second.paneShiftX == 5 && second.paneShiftY == -470 &&
              doc.visualOffset(1) == std::make_pair(5, -470),
          "pane transforms accumulate across translations");
    check(doc.isRevisionRetired(10) == false && doc.targetRevision() == 10,
          "translation does not retire the target revision");
}

static void testInvalidationLocalEditCrossingPhrase() {
    std::cout << "-- feature 22: local edit adds and removes a crossing phrase --\n";
    const std::vector<Block> blocks = {
        makeBlock(1, 1, 1, L"the kinetic"),
        makeBlock(2, 1, 1, L"energy drives"),
        makeBlock(3, 1, 1, L"system"),
    };
    const std::vector<ReadingJoin> joins = {ReadingJoin{1, 2, ReadingJoinKind::SoftWrap},
                                            ReadingJoin{2, 3, ReadingJoinKind::Contiguous}};
    LiveDocument doc;
    doc.setDocument(10, blocks, joins);
    doc.setBlockLines(1, {Box{0, 0, 200, 20}});
    doc.setBlockBounds(1, Box{0, 0, 200, 20});
    doc.setBlockLines(2, {Box{0, 24, 200, 20}});
    doc.setBlockBounds(2, Box{0, 24, 200, 20});
    doc.setBlockBounds(3, Box{0, 48, 200, 20});

    const auto beforeKinetic = doc.find(L"kinetic energy");
    check(beforeKinetic.size() == 1 && beforeKinetic.front().block == 1 &&
              beforeKinetic.front().revision == 1 && beforeKinetic.front().begin == 4 &&
              beforeKinetic.front().end == 18,
          "initial crossing phrase 'kinetic energy' is owned by the first block");
    check(doc.find(L"potential energy").empty(), "'potential energy' is absent before the edit");

    LocalEditGeometry geometry;
    geometry.hasEditRect = true;
    geometry.editRect = Box{120, 4, 60, 12};  // only the last word of block 1
    const Id revisionBefore = doc.documentRevision();
    const auto edit = doc.applyLocalEdit(1, 2, L"the potential", geometry);
    check(edit.kind == ChangeClass::LocalEdit && edit.applied && !edit.extractionFailed,
          "local edit applied");
    check(edit.blockRevision == 2 && edit.blockId == 1 &&
              doc.documentRevision() == revisionBefore + 1,
          "local edit publishes a new block revision and document revision");
    check(containsId(edit.dirtyBlocks, 1) && containsId(edit.dirtyBlocks, 2) &&
              containsId(edit.neighborBlocks, 2),
          "dirty area includes the edited block and its joined phrase neighbor");
    check(edit.expandedToCompleteLines && edit.hasDirtyRect,
          "edit rect expanded to complete line boxes");
    check(edit.dirtyRect.x <= 0.0 && edit.dirtyRect.y <= 0.0 &&
              edit.dirtyRect.x + edit.dirtyRect.width >= 200.0 &&
              edit.dirtyRect.y + edit.dirtyRect.height >= 44.0,
          "dirty rectangle covers the complete edited line plus the neighbor block");
    check(edit.phraseBoundariesRecomputed >= 1, "phrase boundaries adjacent to the edit recomputed");
    check(edit.removedPostings == 11 && edit.addedPostings == 13,
          "old block postings removed and new block postings added");

    const auto afterKinetic = doc.find(L"kinetic energy");
    const auto afterPotential = doc.find(L"potential energy");
    check(afterKinetic.empty(), "crossing match 'kinetic energy' is removed after the edit");
    check(afterPotential.size() == 1 && afterPotential.front().block == 1 &&
              afterPotential.front().revision == 2 && afterPotential.front().begin == 4 &&
              afterPotential.front().end == 20,
          "crossing match 'potential energy' is added with the new revision");
    const auto thePotential = doc.find(L"the potential");
    check(thePotential.size() == 1 && thePotential.front().revision == 2,
          "edited block text is searchable under its new revision");
    const auto energyDrives = doc.find(L"energy drives");
    const Block* secondBlock = doc.block(2);
    check(energyDrives.size() == 1 && energyDrives.front().revision == 1 &&
              secondBlock && secondBlock->revision == 1,
          "untouched neighbor block keeps its text and revision");

    // Edit the last word back: removal and re-addition both directions are verified.
    const auto back = doc.applyLocalEdit(1, 3, L"the kinetic");
    check(back.applied, "second local edit applied");
    check(doc.find(L"potential energy").empty(), "crossing match removed again on reverse edit");
    const auto kineticAgain = doc.find(L"kinetic energy");
    check(kineticAgain.size() == 1 && kineticAgain.front().revision == 3 &&
              kineticAgain.front().begin == 4 && kineticAgain.front().end == 18,
          "crossing match re-added when the phrase forms again");

    // Editing the middle block recomputes the boundary owned by its unchanged neighbor.
    const auto middle = doc.applyLocalEdit(2, 2, L"force drives");
    check(middle.applied && containsId(middle.dirtyBlocks, 1) &&
              containsId(middle.dirtyBlocks, 3),
          "editing the middle block dirties both joined neighbors");
    check(doc.find(L"kinetic energy").empty(), "old crossing match through block 2 is gone");
    const auto kineticForce = doc.find(L"kinetic force");
    check(kineticForce.size() == 1 && kineticForce.front().block == 1 &&
              kineticForce.front().revision == 3 && kineticForce.front().begin == 4,
          "new crossing match owned by the unchanged first block is published");
    check(doc.find(L"force drives").size() == 1 &&
              doc.find(L"force drives").front().revision == 2,
          "edited middle block is searchable");

    const auto missing = doc.applyLocalEdit(999, 1, L"nothing");
    check(!missing.applied, "local edit for an unknown block is rejected");
}

static void testInvalidationReflowReplacementExtractionFailure() {
    std::cout << "-- feature 22: reflow, replacement batch and extraction failure --\n";
    // --- reflow ---
    {
        std::vector<Block> blocks = {
            makeBlock(10, 1, 1, L"alpha beta",
                      {VisualRef{1, 1, 10, 50, 20, 20}, RangeRef{5, 100, 3}}),
            makeBlock(11, 1, 1, L"gamma delta", {VisualRef{1, 1, 10, 80, 20, 20}}),
        };
        const std::vector<ReadingJoin> joins = {ReadingJoin{10, 11, ReadingJoinKind::SoftWrap}};
        LiveDocument doc;
        doc.setDocument(20, blocks, joins);
        check(doc.isNavigable(10) && doc.isNavigable(11), "blocks navigable before reflow");
        const Id revisionBefore = doc.documentRevision();
        const auto reflow = doc.applyReflow({10, 11});
        check(reflow.kind == ChangeClass::Reflow && reflow.reflowedBlocks.size() == 2,
              "reflow identifies both reflowed blocks");
        check(containsId(reflow.providerTextRetained, 10) &&
                  doc.isNavigable(10) && !doc.isVisualStale(10),
              "provider text block remains valid and navigable after reflow");
        check(containsId(reflow.visualLocationsDropped, 10) &&
                  containsId(reflow.visualLocationsDropped, 11) &&
                  reflow.droppedVisualLocators == 2,
              "stale visual locations dropped from provider and visual blocks");
        const Block* providerBlock = doc.block(10);
        check(providerBlock && providerBlock->locations.size() == 1 &&
                  std::holds_alternative<RangeRef>(providerBlock->locations.front()),
              "provider locator kept while stale visual locator removed");
        check(containsId(reflow.blocksRequiringVisualRefresh, 11) &&
                  doc.isVisualStale(11) && !doc.isNavigable(11),
              "visual-only block requires fresh visual observation before navigation");
        const Block* visualBlock = doc.block(11);
        check(visualBlock && visualBlock->locations.empty(),
              "visual-only block has no stale visual locators left");
        check(doc.documentRevision() == revisionBefore + 1 && doc.reflowCount() == 1,
              "reflow increments document revision and count");
        check(doc.find(L"alpha beta").size() == 1 &&
                  doc.find(L"alpha beta gamma").size() == 1,
              "provider text and crossing phrase stay searchable after reflow");
    }

    // --- replacement as one batch ---
    std::vector<Block> oldBlocks = {
        makeBlock(1, 1, 1, L"the kinetic"),
        makeBlock(2, 1, 1, L"energy drives"),
    };
    std::vector<ReadingJoin> oldJoins = {ReadingJoin{1, 2, ReadingJoinKind::SoftWrap}};
    LiveDocument doc;
    doc.setDocument(10, oldBlocks, oldJoins);
    const auto oldHit = doc.find(L"kinetic energy");
    check(oldHit.size() == 1, "old document has the crossing phrase");
    const Id revisionBeforeReplace = doc.documentRevision();

    std::vector<Block> newBlocks = {
        makeBlock(100, 1, 50, L"fresh document"),
        makeBlock(101, 1, 50, L"second line"),
    };
    std::vector<ReadingJoin> newJoins = {ReadingJoin{100, 101, ReadingJoinKind::SoftWrap}};
    const auto replacement = doc.replaceDocument(11, newBlocks, newJoins);
    check(replacement.committed && replacement.kind == ChangeClass::Replacement,
          "replacement committed");
    check(replacement.steps.size() == 4 &&
              replacement.steps[0] == BatchStep::RemoveOldPostings &&
              replacement.steps[1] == BatchStep::AddNewText &&
              replacement.steps[2] == BatchStep::RecomputePhraseBoundaries &&
              replacement.steps[3] == BatchStep::Publish,
          "replacement removes postings, adds text, recomputes boundaries, then publishes");
    check(replacement.retiredRevision == 10 && replacement.newRevision == 11 &&
              replacement.oldTargetRetired && doc.isRevisionRetired(10) &&
              !doc.isRevisionRetired(11),
          "old target revision retired and new revision current");
    check(doc.targetRevision() == 11 && replacement.publishedRevision == 11 &&
              doc.documentRevision() == revisionBeforeReplace + 1,
          "new target revision is published atomically");
    check(replacement.removedPostings == 24 && replacement.addedPostings > 0 &&
              replacement.addedBlocks == 2 && replacement.recomputedBoundaries == 1,
          "replacement reports removed old postings, added text and recomputed boundaries");
    check(doc.find(L"kinetic energy").empty() && doc.find(L"kinetic").empty(),
          "old document hits disappear with the retired revision");
    const auto freshHit = doc.find(L"fresh document");
    check(freshHit.size() == 1 && freshHit.front().block == 100 &&
              freshHit.front().revision == 50,
          "new document text is searchable under the new revision");
    const auto crossing = doc.find(L"document second");
    check(crossing.size() == 1 && crossing.front().block == 100 &&
              crossing.front().revision == 50 && crossing.front().begin == 6 &&
              crossing.front().end == 21,
          "crossing phrase in the replacement is found after boundary recomputation");
    check(doc.find(L"kinetic energy").size() == 0 &&
              (oldHit.empty() || oldHit.front().block != 100),
          "retired old hits are not mixed into the new result list");

    const auto invalidReplacement =
        doc.replaceDocument(11, {makeBlock(200, 1, 1, L"ignored")}, {});
    check(!invalidReplacement.committed && doc.targetRevision() == 11 &&
              doc.find(L"fresh document").size() == 1,
          "replacement reusing the current target revision is rejected without publishing");

    // Replacement where extraction fails for one block marks it unread, not stale searchable.
    const auto failedReplacement =
        doc.replaceDocument(12, {makeBlock(200, 1, 60, L"suspect text"),
                                 makeBlock(201, 1, 60, L"clean text")},
                            {}, {200}, L"extract failed");
    check(failedReplacement.committed && containsId(failedReplacement.unreadBlocks, 200),
          "replacement commits with extraction-failed block marked unread");
    check(doc.isUnread(200) && doc.unreadReason(200) == L"extract failed" && !doc.isNavigable(200),
          "failed block is unread with the recorded reason");
    check(doc.find(L"suspect text").empty() && doc.find(L"clean text").size() == 1,
          "failed block contributes no stale hits while clean block is searchable");
    check(doc.isRevisionRetired(11) && doc.targetRevision() == 12 &&
              failedReplacement.addedPostings == std::wstring(L"clean text").size(),
          "failed block postings excluded and previous target revision retired");

    // --- extraction failure on an existing block ---
    LiveDocument doc2;
    doc2.setDocument(30, oldBlocks, oldJoins);
    check(doc2.find(L"kinetic energy").size() == 1 && doc2.find(L"energy drives").size() == 1,
          "fresh document has in-block and crossing hits before failure");
    doc2.markExtractionFailure(2, L"OCR failed");
    check(doc2.isUnread(2) && doc2.unreadReason(2) == L"OCR failed" &&
              containsId(doc2.unreadBlocks(), 2),
          "extraction failure marks the affected block unread");
    check(doc2.find(L"energy drives").empty() && doc2.find(L"kinetic energy").empty(),
          "stale hits for the unread block and its crossing phrase are removed");
    check(doc2.find(L"kinetic").size() == 1 && doc2.isNavigable(1),
          "unaffected block keeps its hits");
    check(doc2.joins().empty() && doc2.find(L"the kinetic energy").empty(),
          "phrase boundary through the unread block is cut");

    // Local edit that itself fails extraction removes stale hits instead of keeping them.
    LocalEditOutcome failedEdit;
    {
        LiveDocument doc3;
        doc3.setDocument(40, oldBlocks, oldJoins);
        const Id revBefore = doc3.documentRevision();
        failedEdit = doc3.applyLocalEdit(1, 9, L"kinetic rewrite", {}, true, L"timeout");
        check(failedEdit.applied && failedEdit.extractionFailed &&
                  containsId(failedEdit.unreadBlocks, 1),
              "local edit extraction failure is reported with unread block");
        check(doc3.isUnread(1) && doc3.unreadReason(1) == L"timeout" &&
                  doc3.documentRevision() == revBefore + 1,
              "failed local edit marks block unread and advances document revision");
        check(doc3.find(L"kinetic").empty() && doc3.find(L"kinetic energy").empty() &&
                  doc3.find(L"energy drives").size() == 1,
              "failed local edit leaves no stale hits for the affected block");
        const Block* block = doc3.block(1);
        check(block && block->revision == 1 && failedEdit.blockRevision == 1,
              "failed local edit does not publish a new block revision");
    }
}

int main() {
    std::cout << std::unitbuf;
    testQueryCacheTypingScenario();
    testQueryCacheTrigramNarrowingAndRestore();
    testQueryCacheOptionsAndRegex();
    testManualScrollTenPagesThenDragToPage50();
    testChangeDetectDigitCaretSidebarOverlay();
    testChangeDetectGeometryAndNoise();
    testInvalidationClassifyAndTranslation();
    testInvalidationLocalEditCrossingPhrase();
    testInvalidationReflowReplacementExtractionFailure();
    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) return 1;
    std::cout << "ALL PASS\n";
    return 0;
}
