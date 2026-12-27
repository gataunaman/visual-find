#include "../src/document.hpp"
#include "../src/query.hpp"
#include "../src/preview.hpp"
#include "../src/markers.hpp"
#include <cmath>
#include <iostream>
#include <set>
#include <string>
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

static bool approx(double a, double b, double eps = 1e-6) {
    return std::fabs(a - b) <= eps;
}

static QueryOptions advanced() {
    QueryOptions options;
    options.advanced = true;
    return options;
}

static QueryOptions regexMode() {
    QueryOptions options;
    options.mode = QueryMode::Regex;
    return options;
}

static const QueryHit* hitForBlock(const QueryResult& result, Id block) {
    for (const auto& hit : result.hits)
        if (hit.block == block) return &hit;
    return nullptr;
}

// ---------------------------------------------------------------------------
// Feature 27: search controls by role
// ---------------------------------------------------------------------------

static void testRoleFilters() {
    std::cout << "-- feature 27: plain search and role filters --\n";
    std::vector<QueryNode> nodes = {
        makeQueryNode(1, 10, L"Save", ControlRole::Button, true),
        makeQueryNode(2, 10, L"Save", ControlRole::Heading, true),
        makeQueryNode(3, 10, L"Save", ControlRole::Bitmap, true),
    };

    // Test scenario: "Save" on a button, a heading and a bitmap.
    const QueryResult plain = searchQuery(parseQuery(L"Save"), nodes);
    check(plain.hits.size() == 3, "plain search finds Save on button, heading and bitmap");
    check(hitForBlock(plain, 1) && hitForBlock(plain, 2) && hitForBlock(plain, 3),
          "plain hits cover all three node identities");
    check(hitForBlock(plain, 1)->matched == L"Save" && hitForBlock(plain, 2)->matched == L"Save" &&
          hitForBlock(plain, 3)->matched == L"Save",
          "plain hits retain the original spelling");
    check(hitForBlock(plain, 1)->label == L"Save" && hitForBlock(plain, 1)->role == ControlRole::Button &&
          hitForBlock(plain, 1)->roleConfirmed,
          "hit retains the original label for preview and the confirmed role");

    const ParsedQuery button = parseQuery(L"button:save", advanced());
    check(button.valid() && button.terms.size() == 1 && button.terms[0].hasRole &&
          button.terms[0].role == ControlRole::Button && button.terms[0].text == L"save",
          "button:save parses into a typed role filter");
    const QueryResult buttonHits = searchQuery(button, nodes);
    check(buttonHits.hits.size() == 1 && buttonHits.hits[0].block == 1,
          "button filter returns only the confirmed button control");
    check(buttonHits.hits[0].matched == L"Save" && buttonHits.hits[0].label == L"Save" &&
          buttonHits.hits[0].role == ControlRole::Button && buttonHits.hits[0].roleConfirmed,
          "button hit keeps original label, spelling and confirmed role");
    check(button.limitations.empty() && buttonHits.limitations.empty(),
          "supported role filter reports no coverage limitation");

    const QueryResult headingHits = searchQuery(parseQuery(L"heading:save", advanced()), nodes);
    check(headingHits.hits.size() == 1 && headingHits.hits[0].block == 2,
          "heading filter restricts to the heading node");
    const QueryResult bitmapHits = searchQuery(parseQuery(L"bitmap:save", advanced()), nodes);
    check(bitmapHits.hits.size() == 1 && bitmapHits.hits[0].block == 3,
          "bitmap filter restricts to the bitmap node");
    check(searchQuery(parseQuery(L"Button:SAVE", advanced()), nodes).hits.size() == 1,
          "role names and values are matched case-insensitively");

    // An unconfirmed control type (for example OCR text shaped like a button) never passes.
    std::vector<QueryNode> withUnconfirmed = nodes;
    withUnconfirmed.push_back(makeQueryNode(4, 10, L"Save", ControlRole::Button, false));
    check(searchQuery(parseQuery(L"Save"), withUnconfirmed).hits.size() == 4,
          "plain search also finds the unconfirmed Save text");
    const QueryResult confirmedOnly = searchQuery(button, withUnconfirmed);
    check(confirmedOnly.hits.size() == 1 && confirmedOnly.hits[0].block == 1 &&
          confirmedOnly.hits[0].roleConfirmed,
          "button filter excludes an unconfirmed control type");

    // Label naming a checkbox vs a separate literal occurrence related by the provider.
    std::vector<QueryNode> form = {
        makeQueryNode(20, 10, L"Automatic updates", ControlRole::CheckBox, true),
        makeQueryNode(21, 10, L"Automatic updates", ControlRole::Text, false),
        makeQueryNode(22, 10, L"Automatic updates", ControlRole::Text, false),
    };
    form[1].labelFor = 20;
    form[0].labelledBy = 21;
    const QueryResult plainForm = searchQuery(parseQuery(L"automatic updates"), form);
    check(plainForm.hits.size() == 3, "plain search finds checkbox, related label and literal text");
    const QueryHit* checkbox = hitForBlock(plainForm, 20);
    const QueryHit* label = hitForBlock(plainForm, 21);
    const QueryHit* literal = hitForBlock(plainForm, 22);
    check(checkbox && !checkbox->labelOfControl && !checkbox->relatedControl.has_value() &&
          checkbox->role == ControlRole::CheckBox,
          "checkbox node is reported as the control itself");
    check(label && label->labelOfControl && label->relatedControl == Id{20},
          "provider-related label is distinguished and names its control");
    check(literal && !literal->labelOfControl && !literal->relatedControl.has_value(),
          "separate literal occurrence is not confused with a control label");
    const QueryResult checkboxHits = searchQuery(parseQuery(L"checkbox:\"automatic updates\"", advanced()), form);
    check(checkboxHits.hits.size() == 1 && checkboxHits.hits[0].block == 20 &&
          checkboxHits.hits[0].role == ControlRole::CheckBox,
          "checkbox:\"automatic updates\" restricts the phrase to the named checkbox");

    // Unsupported roles stay visible as a coverage limitation.
    const ParsedQuery slider = parseQuery(L"slider:volume", advanced());
    check(slider.valid() && slider.terms.size() == 1 && slider.terms[0].hasRole &&
          slider.terms[0].role == ControlRole::Slider && slider.terms[0].unsupportedRole,
          "slider:volume is parsed as an unsupported role filter");
    check(slider.limitations.size() == 1 &&
          slider.limitations[0].find(L"slider") != std::wstring::npos &&
          slider.limitations[0].find(L"unsupported") != std::wstring::npos,
          "unsupported role is exposed as a coverage limitation");
    const QueryResult sliderResult = searchQuery(slider, nodes);
    check(sliderResult.hits.empty() && sliderResult.limitations.size() == 1,
          "unsupported role yields no unconfirmed hits and keeps the limitation");

    // Unknown role-like prefix (for example a drive letter) is ordinary literal text.
    const ParsedQuery notRole = parseQuery(L"foo:bar", advanced());
    check(notRole.terms.size() == 1 && !notRole.terms[0].hasRole && notRole.terms[0].text == L"foo:bar",
          "unknown role prefix stays literal text");
    const ParsedQuery emptyRole = parseQuery(L"button:", advanced());
    check(emptyRole.valid() && searchQuery(emptyRole, nodes).hits.empty(),
          "empty role filter value is handled without error or hits");
}

// ---------------------------------------------------------------------------
// Feature 28: advanced query parsing and safe regex
// ---------------------------------------------------------------------------

static void testLiteralDefaultsAndTable() {
    std::cout << "-- feature 28: literal default and query table --\n";

    // Ordinary input stays literal: regex metacharacters, quotes and dashes are plain text.
    {
        const ParsedQuery literalMeta = parseQuery(L"INV-[0-9]{4}");
        check(literalMeta.valid() && literalMeta.terms.size() == 1 &&
              !literalMeta.terms[0].hasRole && !literalMeta.terms[0].exclude &&
              literalMeta.terms[0].text == L"INV-[0-9]{4}",
              "normal mode keeps INV-[0-9]{4} literal");
        std::vector<QueryNode> literalDoc = {
            makeQueryNode(1, 1, L"Pattern INV-[0-9]{4} matches identifiers"),
            makeQueryNode(2, 1, L"Invoice INV-2048 approved"),
        };
        const QueryResult literalHits = searchQuery(literalMeta, literalDoc);
        check(literalHits.hits.size() == 1 && literalHits.hits[0].block == 1 &&
              literalHits.hits[0].matched == L"INV-[0-9]{4}",
              "literal query matches the literal bracket pattern, not an identifier");
        const QueryResult regexHits = searchQuery(parseQuery(L"INV-[0-9]{4}", regexMode()), literalDoc);
        check(regexHits.hits.size() == 1 && hitForBlock(regexHits, 2) &&
              hitForBlock(regexHits, 2)->matched == L"INV-2048" &&
              !hitForBlock(regexHits, 1),
              "regex mode finds INV-2048 and does not match the literal bracket text");
    }

    // Table row 1: "save as" -pdf applies exclusions inside the same block or control only.
    {
        std::vector<QueryNode> nodes = {
            makeQueryNode(1, 1, L"Save as PDF"),
            makeQueryNode(2, 1, L"Save as DOC"),
            makeQueryNode(3, 1, L"PDF export guide"),
            makeQueryNode(4, 1, L"Save as", ControlRole::Text, false, 7),
            makeQueryNode(5, 1, L"PDF", ControlRole::Text, false, 7),
            makeQueryNode(6, 2, L"Save as"),
            makeQueryNode(7, 2, L"PDF"),
        };
        const ParsedQuery query = parseQuery(L"\"save as\" -pdf", advanced());
        check(query.valid() && query.terms.size() == 2 && query.terms[0].phrase &&
              !query.terms[0].exclude && query.terms[0].text == L"save as" &&
              query.terms[1].exclude && query.terms[1].text == L"pdf",
              "\"save as\" -pdf parses into a quoted phrase plus an exclusion");
        const QueryResult result = searchQuery(query, nodes);
        check(result.hits.size() == 2 && hitForBlock(result, 2) && hitForBlock(result, 6),
              "exclusions veto only the block or control that contains the excluded term");
        check(!hitForBlock(result, 1), "block containing both save as and pdf is rejected");
        check(!hitForBlock(result, 4), "control whose sibling block contains pdf is rejected");
        check(hitForBlock(result, 2)->matched == L"Save as",
              "phrase hit retains original spelling");
        check(query.limitations.empty(), "valid advanced query reports no limitations");
    }

    // Table row 2: checkbox:"automatic updates" is covered by testRoleFilters; verify quote parse.
    {
        const ParsedQuery query = parseQuery(L"checkbox:\"automatic updates\"", advanced());
        check(query.valid() && query.terms.size() == 1 && query.terms[0].hasRole &&
              query.terms[0].role == ControlRole::CheckBox && query.terms[0].phrase &&
              query.terms[0].text == L"automatic updates",
              "checkbox:\"automatic updates\" keeps the quoted phrase as one role-filtered term");
    }

    // Table row 3: Windows path stays literal in normal mode (and in advanced mode).
    {
        std::vector<QueryNode> nodes = {
            makeQueryNode(1, 1, L"Open C:\\Users\\Fikry\\notes.txt now"),
            makeQueryNode(2, 1, L"path with users but not the drive"),
        };
        const ParsedQuery normalPath = parseQuery(L"C:\\Users\\Fikry");
        check(normalPath.valid() && normalPath.terms.size() == 1 &&
              !normalPath.terms[0].hasRole && normalPath.terms[0].text == L"C:\\Users\\Fikry",
              "normal mode preserves the Windows path as literal text");
        const QueryResult pathHits = searchQuery(normalPath, nodes);
        check(pathHits.hits.size() == 1 && pathHits.hits[0].block == 1 &&
              pathHits.hits[0].matched == L"C:\\Users\\Fikry",
              "literal path matches and retains its original spelling and span");
        const ParsedQuery advancedPath = parseQuery(L"C:\\Users\\Fikry", advanced());
        check(advancedPath.terms.size() == 1 && !advancedPath.terms[0].hasRole &&
              advancedPath.terms[0].text == L"C:\\Users\\Fikry" && advancedPath.limitations.empty(),
              "advanced mode still treats C:\\Users\\Fikry literally");
        check(searchQuery(advancedPath, nodes).hits.size() == 1,
              "advanced path query matches the same block");
    }

    // Table row 4: regex INV-[0-9]{4} highlights only the matching identifier.
    {
        std::vector<QueryNode> nodes = {
            makeQueryNode(1, 1, L"Invoice INV-2048 approved, draft INV-12, copy INV-2026x"),
        };
        const ParsedQuery query = parseQuery(L"INV-[0-9]{4}", regexMode());
        check(query.valid() && query.regex.valid && query.options.mode == QueryMode::Regex,
              "regex mode compiles INV-[0-9]{4}");
        const QueryResult result = searchQuery(query, nodes);
        check(result.hits.size() == 2, "regex matches exactly two four-digit identifiers");
        check(result.hits.size() == 2 && result.hits[0].matched == L"INV-2048" &&
              result.hits[1].matched == L"INV-2026",
              "regex highlights only the matching identifier text");
        if (result.hits.size() == 2) {
            const QueryHit& first = result.hits[0];
            const QueryHit& second = result.hits[1];
            check(first.begin == 8 && first.end == 16 && first.source == SourceSpan{8, 16},
                  "first identifier span covers exactly INV-2048");
            check(second.begin == 46 && second.end == 54 &&
                  nodes[0].block.original.substr(second.source.begin, 8) == L"INV-2026",
                  "second identifier span covers only INV-2026");
        }
        check(!result.regexBudgetExceeded, "simple regex stays inside its step budget");
    }

    // Advanced multiple terms are AND'ed inside one block/control.
    {
        std::vector<QueryNode> nodes = {
            makeQueryNode(1, 1, L"Save as plain text"),
            makeQueryNode(2, 1, L"Save as rich text"),
            makeQueryNode(3, 1, L"Export as plain text"),
        };
        const QueryResult both = searchQuery(parseQuery(L"save \"plain text\"", advanced()), nodes);
        check(both.hits.size() == 2 && both.hits[0].block == 1 && both.hits[1].block == 1,
              "multiple advanced include terms must occur in the same block");
        const QueryResult three = searchQuery(parseQuery(L"a b c d e f g h i j", advanced()), nodes);
        const ParsedQuery truncated = parseQuery(L"a b c d e f g h i j", advanced());
        check(truncated.terms.size() == kMaxQueryTerms && !truncated.limitations.empty(),
              "excess advanced terms are truncated with a visible limitation");
        check(three.hits.empty(), "truncated query does not match unrelated blocks");
    }
}

static void testModesCaseWholeWordsOcr() {
    std::cout << "-- feature 28: case, whole-word, OCR-variant modes --\n";
    {
        std::vector<QueryNode> nodes = {makeQueryNode(1, 1, L"Enabled enabled ENABLED")};
        const QueryResult folded = searchQuery(parseQuery(L"enabled"), nodes);
        check(folded.hits.size() == 3, "default search is case-insensitive");
        QueryOptions sensitive;
        sensitive.caseSensitive = true;
        const QueryResult upper = searchQuery(parseQuery(L"Enabled", sensitive), nodes);
        check(upper.hits.size() == 1 && upper.hits[0].matched == L"Enabled" &&
              upper.hits[0].source == SourceSpan{0, 7},
              "case-sensitive mode matches only the exact cased spelling");
        const QueryResult allCaps = searchQuery(parseQuery(L"ENABLED", sensitive), nodes);
        check(allCaps.hits.size() == 1 && allCaps.hits[0].matched == L"ENABLED" &&
              allCaps.hits[0].source == SourceSpan{16, 23},
              "case-sensitive mode locates the uppercase occurrence");
        const QueryResult lower = searchQuery(parseQuery(L"enabled", sensitive), nodes);
        check(lower.hits.size() == 1 && lower.hits[0].source == SourceSpan{8, 15},
              "case-sensitive mode locates the lowercase occurrence");
    }
    {
        std::vector<QueryNode> nodes = {makeQueryNode(1, 1, L"enabled enabledly preenabled")};
        check(searchQuery(parseQuery(L"enabled"), nodes).hits.size() == 3,
              "without whole-word mode substrings inside longer words also match");
        QueryOptions whole;
        whole.wholeWords = true;
        const QueryResult result = searchQuery(parseQuery(L"enabled", whole), nodes);
        check(result.hits.size() == 1 && result.hits[0].matched == L"enabled" &&
              result.hits[0].source == SourceSpan{0, 7},
              "whole-word mode matches only the standalone word");
    }
    {
        std::vector<QueryNode> nodes = {makeQueryNode(1, 1, L"c0mputer and computer")};
        check(searchQuery(parseQuery(L"computer"), nodes).hits.size() == 1,
              "OCR variants are off by default");
        QueryOptions variants;
        variants.ocrVariants = true;
        const QueryResult result = searchQuery(parseQuery(L"computer", variants), nodes);
        check(result.hits.size() == 2 && result.hits[0].matched == L"c0mputer" &&
              result.hits[1].matched == L"computer",
              "OCR variant mode matches 0/o confusion and preserves source spelling");
    }
}

static void testUnicodeSourceSpans() {
    std::cout << "-- feature 28: composed vs decomposed Unicode source spans --\n";
    std::vector<QueryNode> nodes = {
        makeQueryNode(1, 1, L"cafe\u0301"),
        makeQueryNode(2, 1, L"caf\u00E9"),
        makeQueryNode(3, 1, L"CAFE\u0301"),
    };
    check(nodes[0].block.normalized == nodes[1].block.normalized &&
          nodes[0].block.normalized == L"caf\u00E9",
          "composed and decomposed spellings share one normalized text");
    const QueryResult result = searchQuery(parseQuery(L"caf\u00E9"), nodes);
    check(result.hits.size() == 3, "one composed query matches composed and decomposed blocks");
    const QueryHit* decomposed = hitForBlock(result, 1);
    const QueryHit* composed = hitForBlock(result, 2);
    const QueryHit* upperDecomposed = hitForBlock(result, 3);
    check(decomposed && composed && upperDecomposed,
          "all Unicode spellings are reported");
    if (decomposed && composed && upperDecomposed) {
        check(decomposed->begin == 0 && decomposed->end == 4 && composed->begin == 0 &&
              composed->end == 4 && upperDecomposed->begin == 0 && upperDecomposed->end == 4,
              "normalized hit spans are identical for composed and decomposed input");
        check(decomposed->source == SourceSpan{0, 5} && composed->source == SourceSpan{0, 4},
              "source spans cover the combining mark for decomposed text and stay 4 for composed");
        check(decomposed->matched == L"cafe\u0301" && composed->matched == L"caf\u00E9" &&
              upperDecomposed->matched == L"CAFE\u0301",
              "matched source spelling preserves each original form");
    }
    const QueryResult decomposedQuery = searchQuery(parseQuery(L"cafe\u0301"), nodes);
    check(decomposedQuery.hits.size() == 3 &&
          hitForBlock(decomposedQuery, 2) &&
          hitForBlock(decomposedQuery, 2)->source == SourceSpan{0, 4},
          "a decomposed query normalizes and matches the composed block");
    QueryOptions sensitive;
    sensitive.caseSensitive = true;
    const QueryResult cased = searchQuery(parseQuery(L"CAF\u00C9", sensitive), nodes);
    check(cased.hits.size() == 1 && cased.hits[0].block == 3 &&
          cased.hits[0].source == SourceSpan{0, 5} &&
          cased.hits[0].matched == L"CAFE\u0301",
          "case-sensitive mode still maps composed/decomposed source spans correctly");
}

static void testRoleSyntaxLiteral() {
    std::cout << "-- feature 28: role syntax remains searchable literally --\n";
    std::vector<QueryNode> nodes = {
        makeQueryNode(40, 1, L"Use button:save in docs", ControlRole::Text, false),
        makeQueryNode(41, 1, L"Save", ControlRole::Button, true),
    };
    const ParsedQuery normal = parseQuery(L"button:save");
    check(normal.terms.size() == 1 && !normal.terms[0].hasRole &&
          normal.terms[0].text == L"button:save",
          "normal mode treats button:save as literal text");
    const QueryResult literalHits = searchQuery(normal, nodes);
    check(literalHits.hits.size() == 1 && literalHits.hits[0].block == 40 &&
          literalHits.hits[0].matched == L"button:save",
          "literal role syntax matches the text block");
    const ParsedQuery quoted = parseQuery(L"\"button:save\"", advanced());
    check(quoted.terms.size() == 1 && !quoted.terms[0].hasRole && quoted.terms[0].phrase &&
          quoted.terms[0].text == L"button:save",
          "advanced quoted role syntax stays literal");
    const QueryResult quotedHits = searchQuery(quoted, nodes);
    check(quotedHits.hits.size() == 1 && quotedHits.hits[0].block == 40,
          "quoted button:save matches the literal text, not the button control");
    const QueryResult filterHits = searchQuery(parseQuery(L"button:save", advanced()), nodes);
    check(filterHits.hits.size() == 1 && filterHits.hits[0].block == 41 &&
          filterHits.hits[0].role == ControlRole::Button,
          "unquoted advanced button:save applies the role filter");
}

static void testRegexBehaviourAndSafety() {
    std::cout << "-- feature 28: regex behaviour, progress and inline errors --\n";
    auto matchTexts = [](const wchar_t* pattern, const wchar_t* text, QueryOptions options = {}) {
        options.mode = QueryMode::Regex;
        std::vector<QueryNode> nodes = {makeQueryNode(1, 1, text)};
        const ParsedQuery query = parseQuery(pattern, options);
        std::vector<std::wstring> matched;
        if (query.valid()) {
            for (const auto& hit : searchQuery(query, nodes).hits) matched.push_back(hit.matched);
        }
        return matched;
    };

    const auto groups = matchTexts(L"(cat|dog)s?", L"Cats DOG bird");
    check(groups.size() == 2 && groups[0] == L"Cats" && groups[1] == L"DOG",
          "alternation, groups and quantifiers match with original spelling");
    const auto classes = matchTexts(L"\\d+", L"abc 123 def 45");
    check(classes.size() == 2 && classes[0] == L"123" && classes[1] == L"45",
          "shorthand digit class and plus quantifier find both numbers");
    const auto dots = matchTexts(L"invoice\\.pdf", L"invoiceXpdf invoice.pdf");
    check(dots.size() == 1 && dots[0] == L"invoice.pdf", "escaped dot matches only a literal dot");
    const auto anchored = matchTexts(L"^inv", L"inv-1 inv-2");
    check(anchored.size() == 1 && anchored[0] == L"inv", "start anchor matches only at block start");
    QueryOptions whole;
    whole.wholeWords = true;
    const auto wholeNumbers = matchTexts(L"\\d+", L"abc 123 x45", whole);
    check(wholeNumbers.size() == 1 && wholeNumbers[0] == L"123",
          "whole-word mode applies word boundaries to regex matches");
    QueryOptions sensitive;
    sensitive.caseSensitive = true;
    const auto casedRegex = matchTexts(L"Inv-[0-9]+", L"Inv-7 inv-8 INV-9", sensitive);
    check(casedRegex.size() == 1 && casedRegex[0] == L"Inv-7",
          "case-sensitive regex distinguishes cased identifiers");

    // Zero-length match progress: patterns that can match empty never hang or emit empty hits.
    const auto star = matchTexts(L"a*", L"aa b");
    check(star.size() == 1 && star[0] == L"aa",
          "a* emits the non-empty match and skips zero-length matches");
    const auto none = matchTexts(L"x*", L"abc");
    check(none.empty(), "x* on abc terminates with no highlights");
    const auto startAnchor = matchTexts(L"^", L"abc");
    check(startAnchor.empty(), "empty anchored match terminates without a highlight");
    const auto middle = matchTexts(L"b*", L"abba");
    check(middle.size() == 1 && middle[0] == L"bb",
          "b* skips leading empty match and finds the non-empty run");
    const auto endAnchor = matchTexts(L"$", L"abc");
    check(endAnchor.empty(), "end anchor zero-length match terminates");

    // Invalid patterns produce inline errors and no hits without throwing or looping.
    {
        const std::vector<std::wstring> invalid = {
            L"(", L"[a-", L"*a", L"a**", L"a{3,1}", L"(?=a)", L"a\\q", L"\\", L"a{100}", L"[z-a]", L"a)", L"a{3",
        };
        std::vector<QueryNode> nodes = {makeQueryNode(1, 1, L"abc 123")};
        bool allInline = true;
        bool allEmpty = true;
        for (const auto& pattern : invalid) {
            const ParsedQuery query = parseQuery(pattern, regexMode());
            if (query.valid() || query.error.empty()) allInline = false;
            if (!searchQuery(query, nodes).hits.empty()) allEmpty = false;
        }
        check(allInline, "invalid regex patterns report an inline error instead of throwing");
        check(allEmpty, "invalid regex patterns return no hits");
        check(parseQuery(L"(", regexMode()).error.find(L"position 1") != std::wstring::npos,
              "inline error names the failing pattern position");
        const std::wstring longPattern(300, L'a');
        QueryOptions options = regexMode();
        const ParsedQuery tooLong = parseQuery(longPattern, options);
        check(!tooLong.valid() && tooLong.error.find(L"pattern too long") != std::wstring::npos,
              "over-long pattern is rejected before parsing");
        check(parseQuery(L"", regexMode()).valid(), "empty regex is valid and simply matches nothing");
    }

    // Bounded execution: NFA simulation handles nested quantifiers linearly, and a small explicit
    // budget stops a huge input with a visible flag instead of hanging the editor.
    {
        QueryOptions options = regexMode();
        std::vector<QueryNode> shortText = {makeQueryNode(1, 1, std::wstring(30, L'a'))};
        const ParsedQuery nested = parseQuery(L"(a+)+b", options);
        check(nested.valid(), "nested quantifier pattern compiles");
        const QueryResult shortResult = searchQuery(nested, shortText);
        check(!shortResult.regexBudgetExceeded && shortResult.hits.empty(),
              "nested quantifier on 30 chars finishes within default budget with no hit");
        QueryOptions tight = regexMode();
        tight.maxRegexSteps = 50;
        std::vector<QueryNode> longText = {makeQueryNode(1, 1, std::wstring(5000, L'a'))};
        const QueryResult stopped = searchQuery(parseQuery(L"(a+)+b", tight), longText);
        check(stopped.regexBudgetExceeded,
              "regex stops at the configured step budget and reports it");
        check(stopped.hits.empty(), "budget-truncated regex does not publish partial bogus hits");
    }

    // Compile once per query revision through QueryEngine.
    {
        std::vector<QueryNode> nodes = {makeQueryNode(1, 1, L"Invoice INV-2048")};
        QueryEngine engine;
        const std::size_t first = engine.setQuery(L"INV-[0-9]{4}", regexMode());
        check(first == 1 && engine.revision() == 1 && engine.compileCount() == 1,
              "first query revision compiles once");
        const QueryResult initial = engine.search(nodes);
        check(initial.hits.size() == 1 && initial.hits[0].matched == L"INV-2048",
              "engine search uses the compiled query");
        const std::size_t unchanged = engine.setQuery(L"INV-[0-9]{4}", regexMode());
        check(unchanged == 1 && engine.compileCount() == 1 && engine.revision() == 1,
              "unchanged query reuses its revision without recompiling");
        engine.search(nodes);
        engine.search(nodes);
        check(engine.compileCount() == 1, "repeated searches do not recompile the pattern");
        const std::size_t edited = engine.setQuery(L"INV-[0-9]{3}", regexMode());
        check(edited == 2 && engine.revision() == 2 && engine.compileCount() == 2,
              "edited query advances the revision and compiles once");
        const std::size_t invalid = engine.setQuery(L"INV-[", regexMode());
        check(invalid == 3 && !engine.parsed().valid() &&
              engine.parsed().error.find(L"unterminated character class") != std::wstring::npos,
              "engine keeps invalid pattern error inline");
        check(engine.search(nodes).hits.empty(),
              "engine stays responsive and returns no hits for invalid input");
        const std::size_t recovered = engine.setQuery(L"INV-[0-9]{4}", regexMode());
        check(recovered == 4 && engine.search(nodes).hits.size() == 1,
              "engine recovers after an invalid pattern edit");
    }
}

// ---------------------------------------------------------------------------
// Feature 29: context previews
// ---------------------------------------------------------------------------

static PreviewInput makePreviewInput(Id blockId, const std::wstring& original, double centerY,
                                     const std::wstring& paneName = L"Settings") {
    PreviewInput input;
    input.block = makeBlock(blockId, /*pane*/ 1, /*revision*/ 1, original);
    const auto hits = DocumentIndex({input.block}).find(L"enabled");
    if (!hits.empty()) input.hit = hits.front();
    else input.hit = Hit{blockId, 1, 0, 0};
    input.paneName = paneName;
    input.centerY = centerY;
    return input;
}

static void testPreviewsExactScenario() {
    std::cout << "-- feature 29: five identical labels under different headings --\n";
    const std::vector<std::wstring> headingNames = {L"Bluetooth", L"Wi-Fi", L"Display", L"Sound", L"Storage"};
    std::vector<HeadingRef> headings;
    std::vector<PreviewInput> inputs;
    for (std::size_t i = 0; i < headingNames.size(); ++i) {
        headings.push_back(HeadingRef{static_cast<Id>(100 + i), 1,
                                      static_cast<double>(100 + 300 * static_cast<int>(i)),
                                      headingNames[i]});
        inputs.push_back(makePreviewInput(static_cast<Id>(i + 1),
                                          L"Enabled for all signed-in users",
                                          static_cast<double>(130 + 300 * static_cast<int>(i))));
    }

    LazyPreviews previews(inputs, headings, ViewportRange{0.0, 500.0}, /*currentFrame*/ 42);
    check(previews.buildCount() == 0 && previews.preview(0) == nullptr && !previews.isBuilt(0),
          "previews are not generated before any row is visible");

    previews.setVisibleRange(0, 2);
    check(previews.buildCount() == 2 && previews.isBuilt(0) && previews.isBuilt(1) &&
          !previews.isBuilt(2) && previews.preview(2) == nullptr,
          "only the two visible rows are generated lazily");
    const Preview* first = previews.preview(0);
    const Preview* second = previews.preview(1);
    check(first && second && first->paneName == L"Settings" &&
          second->paneName == L"Settings",
          "visible previews include the pane name");
    check(first && first->heading == L"Bluetooth" && second && second->heading == L"Wi-Fi",
          "visible previews identify Bluetooth and Wi-Fi before any navigation");
    check(first && first->excerpt.find(L"Enabled") != std::wstring::npos &&
          first->excerpt.substr(first->matchBegin, first->matchEnd - first->matchBegin) == L"Enabled",
          "excerpt preserves original wording and highlights the hit");
    check(first && first->location.relation == RelativeLocation::Current &&
          second && second->location.relation == RelativeLocation::Current,
          "rows inside the viewport report a current location");

    previews.setVisibleRange(2, 5);
    check(previews.buildCount() == 5 && previews.isBuilt(2) && previews.isBuilt(3) &&
          previews.isBuilt(4),
          "scrolling down generates only the newly visible rows");
    const Preview* third = previews.preview(2);
    const Preview* fourth = previews.preview(3);
    const Preview* fifth = previews.preview(4);
    check(third && third->heading == L"Display" && fourth && fourth->heading == L"Sound" &&
          fifth && fifth->heading == L"Storage",
          "each of the five identical Enabled labels identifies its setting heading");
    check(third && third->location.relation == RelativeLocation::Below &&
          approx(third->location.distance, 230.0) && fourth &&
          approx(fourth->location.distance, 530.0) && fifth &&
          approx(fifth->location.distance, 830.0),
          "offscreen previews report relative distance below the current view");
    std::set<std::wstring> distinctHeadings;
    for (std::size_t i = 0; i < 5; ++i) {
        const Preview* preview = previews.preview(i);
        if (preview) distinctHeadings.insert(preview->heading);
    }
    check(distinctHeadings.size() == 5,
          "all five previews carry distinct setting headings before navigation");

    previews.setVisibleRange(0, 2);
    check(previews.buildCount() == 5,
          "scrolling back reuses built previews without regenerating them");

    // Changing the viewport invalidates relative locations and refreshes visible rows only.
    previews.setViewport(ViewportRange{600.0, 1200.0});
    check(previews.buildCount() == 7 && previews.isBuilt(0) && previews.isBuilt(1) &&
          !previews.isBuilt(2) && previews.preview(2) == nullptr,
          "viewport change regenerates only the currently visible rows");
    const Preview* movedFirst = previews.preview(0);
    const Preview* movedSecond = previews.preview(1);
    check(movedFirst && movedFirst->location.relation == RelativeLocation::Above &&
          approx(movedFirst->location.distance, 470.0) &&
          movedSecond && movedSecond->location.relation == RelativeLocation::Above &&
          approx(movedSecond->location.distance, 170.0),
          "relative locations update against the resized viewport");
    check(movedFirst && movedFirst->heading == L"Bluetooth",
          "heading identification survives viewport changes");
}

static void testPreviewExcerptsAndCrop() {
    std::cout << "-- feature 29: excerpt boundaries, original spelling and crop rules --\n";
    const Block sentence = makeBlock(1, 1, 1, L"alpha beta gamma delta epsilon zeta eta");
    const auto deltaHits = DocumentIndex({sentence}).find(L"delta");
    check(deltaHits.size() == 1, "delta occurs once in the excerpt fixture");
    if (!deltaHits.empty()) {
        const Hit hit = deltaHits.front();
        const PreviewExcerpt six = buildExcerpt(sentence, hit, 6, 6);
        check(six.text == L"\u2026gamma delta\u2026" && six.trimmedStart && six.trimmedEnd,
              "excerpt trims at word boundaries with ellipses");
        check(six.matchBegin == 7 && six.matchEnd == 12 &&
              six.text.substr(six.matchBegin, six.matchEnd - six.matchBegin) == L"delta",
              "excerpt highlight offsets point at the match");
        const PreviewExcerpt three = buildExcerpt(sentence, hit, 3, 3);
        check(three.text == L"\u2026delta\u2026" && three.matchBegin == 1 &&
              three.matchEnd == 6,
              "partial words at both window edges are dropped entirely");
        const PreviewExcerpt full = buildExcerpt(sentence, hit, 100, 100);
        check(full.text == sentence.original && !full.trimmedStart && !full.trimmedEnd &&
              full.matchBegin == 17 && full.matchEnd == 22,
              "wide context keeps the entire original block without ellipses");
    }
    const Block cased = makeBlock(2, 1, 1, L"Bluetooth: Enabled");
    const auto enabledHits = DocumentIndex({cased}).find(L"enabled");
    check(enabledHits.size() == 1, "enabled occurs once in the cased fixture");
    if (!enabledHits.empty()) {
        const PreviewExcerpt excerpt = buildExcerpt(cased, enabledHits.front(), 100, 100);
        check(excerpt.text == L"Bluetooth: Enabled" && excerpt.matchBegin == 11 &&
              excerpt.matchEnd == 18 &&
              excerpt.text.substr(excerpt.matchBegin, excerpt.matchEnd - excerpt.matchBegin) == L"Enabled",
              "excerpt preserves original case and punctuation");
    }
    const Block combined = makeBlock(3, 1, 1, L"cafe\u0301 settings");
    const auto cafeHits = DocumentIndex({combined}).find(L"caf\u00E9");
    check(cafeHits.size() == 1, "composed query finds decomposed block in preview fixture");
    if (!cafeHits.empty()) {
        const PreviewExcerpt excerpt = buildExcerpt(combined, cafeHits.front(), 100, 100);
        check(excerpt.text.substr(excerpt.matchBegin, excerpt.matchEnd - excerpt.matchBegin) ==
              L"cafe\u0301",
              "excerpt highlight includes the combining mark source span");
        const PreviewExcerpt tight = buildExcerpt(combined, cafeHits.front(), 100, 2);
        check(tight.text == L"cafe\u0301\u2026" && tight.matchEnd == 5 &&
              tight.trimmedEnd && !tight.trimmedStart,
              "trimming keeps the complete composed/decomposed match span");
    }

    // Heading lookup only considers earlier headings in the same pane.
    std::vector<HeadingRef> headings = {
        HeadingRef{10, 1, 100.0, L"Bluetooth"},
        HeadingRef{11, 2, 50.0, L"Other pane"},
    };
    check(nearestHeading(headings, 1, 130.0) && nearestHeading(headings, 1, 130.0)->text == L"Bluetooth",
          "nearest known heading at or above the hit is selected in the same pane");
    check(!nearestHeading(headings, 1, 20.0).has_value(),
          "no heading is reported before the first known heading");
    check(!nearestHeading(headings, 1, 500.0).has_value() == false &&
          nearestHeading(headings, 1, 500.0)->text == L"Bluetooth",
          "a later hit keeps the nearest preceding heading");
    check(!nearestHeading(headings, 3, 500.0).has_value(),
          "headings from other panes are ignored");

    // Crop rules: current or explicitly earlier only.
    PreviewInput current = makePreviewInput(1, L"Enabled", 130.0);
    current.frame = 42;
    current.segment = 9;
    current.cropBounds = Box{10, 20, 30, 40};
    const Preview currentPreview = buildPreview(current, headings, ViewportRange{0, 500}, 42);
    check(currentPreview.crop && currentPreview.crop->current &&
          !currentPreview.crop->earlierObservation &&
          currentPreview.crop->caption == L"current observation" &&
          currentPreview.crop->bounds == Box{10, 20, 30, 40} &&
          currentPreview.crop->segment == 9,
          "current observation contributes its source image crop");

    PreviewInput stale = current;
    stale.frame = 7;
    stale.earlierObservation = false;
    const Preview stalePreview = buildPreview(stale, headings, ViewportRange{0, 500}, 42);
    check(!stalePreview.crop.has_value(),
          "a stale observation without an explicit earlier mark shows no source crop");

    PreviewInput earlier = stale;
    earlier.earlierObservation = true;
    const Preview earlierPreview = buildPreview(earlier, headings, ViewportRange{0, 500}, 42);
    check(earlierPreview.crop && !earlierPreview.crop->current &&
          earlierPreview.crop->earlierObservation &&
          earlierPreview.crop->caption == L"earlier observation" &&
          earlierPreview.crop->frame == 7,
          "stale observation explicitly marked earlier contributes a labelled crop");

    PreviewInput emptyBounds = current;
    emptyBounds.cropBounds = Box{10, 20, 0, 40};
    check(!buildPreview(emptyBounds, headings, ViewportRange{0, 500}, 42).crop.has_value(),
          "empty crop bounds never produce a crop");

    PreviewInput unknown = makePreviewInput(2, L"Enabled", 130.0);
    unknown.locationKnown = false;
    const Preview unknownPreview = buildPreview(unknown, {}, ViewportRange{0, 500}, 42);
    check(!unknownPreview.hasHeading() && unknownPreview.heading.empty(),
          "missing heading stays explicitly unknown");
    check(unknownPreview.location.relation == RelativeLocation::Unknown &&
          unknownPreview.location.text == L"location unknown",
          "unknown location is labelled instead of guessed");
}

// ---------------------------------------------------------------------------
// Feature 30: markers along a scroll range
// ---------------------------------------------------------------------------

static void testMarkerMappingAndResize() {
    std::cout << "-- feature 30: first/middle/last markers, resize and destination --\n";
    const ContentExtent extent{true, 0.0, 3000.0};
    const double trackHeight = 300.0;
    std::vector<MarkerHit> hits = {
        MarkerHit{1, 0, 20.0},     // first line
        MarkerHit{2, 0, 1500.0},   // middle line
        MarkerHit{3, 0, 2980.0},   // last line
    };
    const MarkerTrack track = buildMarkerTrack(hits, trackHeight, extent);
    check(track.presentation == MarkerPresentation::SingleTrack && track.extentReliable,
          "reliable extent produces a single marker track");
    check(track.totalHits == 3 && track.groups.size() == 1 && track.groups[0].positioned,
          "all three hits are placed in one positioned group");
    const auto& clusters = track.groups[0].clusters;
    check(clusters.size() == 3 && track.clusterCount() == 3,
          "first, middle and last markers form three separate clusters");
    check(clusters.size() == 3 && clusters[0].position && clusters[1].position &&
          clusters[2].position && approx(*clusters[0].position, 2.0) &&
          approx(*clusters[1].position, 150.0) && approx(*clusters[2].position, 298.0),
          "positions follow T * clamp(y/H, 0, 1)");
    check(clusters.size() == 3 && clusters[0].hits == std::vector<Id>{1} &&
          clusters[1].hits == std::vector<Id>{2} && clusters[2].hits == std::vector<Id>{3} &&
          clusters[0].count == 1 && clusters[1].count == 1 && clusters[2].count == 1,
          "marker order is first, middle, last with count 1 each");
    check(clusters.size() == 3 && clusters[0].centerY == 20.0 &&
          clusters[1].centerY == 1500.0 && clusters[2].centerY == 2980.0,
          "clusters retain the hit center for destination calculation");

    check(markerPosition(0.0, trackHeight, extent) && approx(*markerPosition(0.0, trackHeight, extent), 0.0),
          "top of content maps to track start");
    check(markerPosition(3000.0, trackHeight, extent) &&
          approx(*markerPosition(3000.0, trackHeight, extent), 300.0),
          "bottom of content maps to track end");
    check(markerPosition(-50.0, trackHeight, extent) &&
          approx(*markerPosition(-50.0, trackHeight, extent), 0.0) &&
          markerPosition(4000.0, trackHeight, extent) &&
          approx(*markerPosition(4000.0, trackHeight, extent), 300.0),
          "positions outside the content extent are clamped to the track");

    // Destination scroll offset: separate from marker placement and depends on viewport.
    const ScrollPlacement viewport600{600.0, 0.5};
    const ScrollPlacement viewport900{900.0, 0.5};
    const auto destFirst = destinationScrollOffset(20.0, extent, viewport600);
    const auto destMiddle = destinationScrollOffset(1500.0, extent, viewport600);
    const auto destLast = destinationScrollOffset(2980.0, extent, viewport600);
    check(destFirst && approx(*destFirst, 0.0) && destMiddle && approx(*destMiddle, 1200.0) &&
          destLast && approx(*destLast, 2400.0),
          "destination offsets place lines with clamping to the content extent");
    const auto selectedBefore = selectedDestinationScrollOffset(track, 0, 1, extent, viewport600);
    check(selectedBefore && approx(*selectedBefore, 1200.0),
          "selected middle cluster destination is computed from centerY and placement");

    // Resize viewport: marker positions and order stay fixed, destination changes.
    const auto resizedMiddle = destinationScrollOffset(1500.0, extent, viewport900);
    const auto resizedLast = destinationScrollOffset(2980.0, extent, viewport900);
    check(resizedMiddle && approx(*resizedMiddle, 1050.0) && resizedLast && approx(*resizedLast, 2100.0),
          "resizing the viewport changes destination scroll offsets");
    const auto selectedAfter = selectedDestinationScrollOffset(track, 0, 1, extent, viewport900);
    check(selectedAfter && approx(*selectedAfter, 1050.0),
          "selected destination follows the resized viewport");
    const MarkerTrack rebuilt = buildMarkerTrack(hits, trackHeight, extent);
    check(rebuilt.groups.size() == 1 && rebuilt.groups[0].clusters.size() == 3 &&
          rebuilt.groups[0].clusters[1].position &&
          approx(*rebuilt.groups[0].clusters[1].position, 150.0) &&
          rebuilt.groups[0].clusters[0].hits == std::vector<Id>{1} &&
          rebuilt.groups[0].clusters[2].hits == std::vector<Id>{3},
          "marker order and positions are unchanged by viewport resizing");
    check(approx(*markerPosition(1500.0, trackHeight, extent), 150.0),
          "marker mapping does not depend on viewport height");

    const ScrollPlacement topPlacement{600.0, 0.0};
    const ScrollPlacement bottomPlacement{600.0, 1.0};
    const auto preferredTop = destinationScrollOffset(1500.0, extent, topPlacement);
    const auto preferredBottom = destinationScrollOffset(1500.0, extent, bottomPlacement);
    check(preferredTop && approx(*preferredTop, 1500.0) && preferredBottom &&
          approx(*preferredBottom, 900.0),
          "preferred line placement changes the destination offset");
    const ScrollPlacement tallViewport{4000.0, 0.5};
    const auto tall = destinationScrollOffset(1500.0, extent, tallViewport);
    check(tall && approx(*tall, 0.0), "viewport taller than the content clamps to the origin");
    check(!selectedDestinationScrollOffset(track, 1, 0, extent, viewport600) &&
          !selectedDestinationScrollOffset(track, 0, 3, extent, viewport600),
          "invalid cluster selection yields no destination");
}

static void testMarkerOriginClustersSegments() {
    std::cout << "-- feature 30: nonzero origin, clusters, segments, unreliable extent --\n";
    {
        const ContentExtent extent{true, 500.0, 3000.0};
        check(markerPosition(500.0, 300.0, extent) && approx(*markerPosition(500.0, 300.0, extent), 0.0) &&
              markerPosition(2000.0, 300.0, extent) &&
              approx(*markerPosition(2000.0, 300.0, extent), 150.0) &&
              markerPosition(3500.0, 300.0, extent) &&
              approx(*markerPosition(3500.0, 300.0, extent), 300.0),
              "nonzero document origin shifts marker mapping");
        check(markerPosition(100.0, 300.0, extent) &&
              approx(*markerPosition(100.0, 300.0, extent), 0.0) &&
              markerPosition(4000.0, 300.0, extent) &&
              approx(*markerPosition(4000.0, 300.0, extent), 300.0),
              "marker mapping clamps around a nonzero origin");
        const ScrollPlacement viewport{600.0, 0.5};
        const auto mid = destinationScrollOffset(2000.0, extent, viewport);
        const auto top = destinationScrollOffset(500.0, extent, viewport);
        const auto bottom = destinationScrollOffset(3500.0, extent, viewport);
        check(mid && approx(*mid, 1700.0) && top && approx(*top, 500.0) && bottom &&
              approx(*bottom, 2900.0),
              "destination offsets clamp to the nonzero content origin and extent");
    }
    {
        const ContentExtent extent{true, 0.0, 1000.0};
        std::vector<MarkerHit> hits = {
            MarkerHit{1, 0, 100.0}, MarkerHit{2, 0, 102.0}, MarkerHit{3, 0, 105.0},
            MarkerHit{4, 0, 200.0}, MarkerHit{5, 0, 202.0}, MarkerHit{6, 0, 500.0},
        };
        const MarkerTrack track = buildMarkerTrack(hits, 100.0, extent);
        const auto& clusters = track.groups[0].clusters;
        check(track.presentation == MarkerPresentation::SingleTrack && clusters.size() == 3 &&
              track.clusterCount() == 3 && track.totalHits == 6,
              "nearby markers within one display pixel are clustered together");
        check(clusters.size() == 3 && clusters[0].count == 3 &&
              clusters[0].hits == (std::vector<Id>{1, 2, 3}) &&
              clusters[0].position && approx(*clusters[0].position, 10.0) &&
              clusters[0].centerY == 100.0,
              "first cluster exposes count 3 with its anchor position and representative center");
        check(clusters.size() == 3 && clusters[1].count == 2 &&
              clusters[1].hits == (std::vector<Id>{4, 5}) &&
              clusters[1].position && approx(*clusters[1].position, 20.0) &&
              clusters[1].centerY == 200.0 &&
              clusters[2].count == 1 && clusters[2].position && approx(*clusters[2].position, 50.0),
              "remaining clusters keep order, counts and representative centers");
        const MarkerTrack precise = buildMarkerTrack(hits, 100.0, extent, 0.0);
        check(precise.groups[0].clusters.size() == 6,
              "zero pixel tolerance keeps every distinct position as its own cluster");
        std::vector<Id> ordered;
        for (const auto& cluster : clusters)
            for (Id id : cluster.hits) ordered.push_back(id);
        check(ordered == (std::vector<Id>{1, 2, 3, 4, 5, 6}),
              "cluster flattening preserves marker order");
    }
    {
        const ContentExtent extent{true, 0.0, 1000.0};
        std::vector<MarkerHit> hits = {
            MarkerHit{1, 1, 100.0}, MarkerHit{2, 1, 105.0}, MarkerHit{3, 2, 100.0},
        };
        const MarkerTrack track = buildMarkerTrack(hits, 100.0, extent);
        check(track.presentation == MarkerPresentation::SegmentedTrack &&
              track.groups.size() == 2 && track.groups[0].segment == 1 &&
              track.groups[1].segment == 2,
              "disconnected segments produce a segmented track in first-seen order");
        check(track.groups[0].positioned && track.groups[1].positioned &&
              track.groups[0].clusters.size() == 1 && track.groups[0].clusters[0].count == 2 &&
              track.groups[0].clusters[0].hits == (std::vector<Id>{1, 2}) &&
              track.groups[1].clusters.size() == 1 && track.groups[1].clusters[0].count == 1 &&
              track.totalHits == 3 && track.clusterCount() == 2,
              "segments cluster internally but never merge across disconnected segments");
    }
    {
        const ContentExtent unreliable{false, 0.0, 1000.0};
        std::vector<MarkerHit> hits = {
            MarkerHit{1, 1, 100.0}, MarkerHit{2, 1, 105.0}, MarkerHit{3, 2, 100.0},
        };
        const MarkerTrack track = buildMarkerTrack(hits, 100.0, unreliable);
        check(track.presentation == MarkerPresentation::GroupedList && !track.extentReliable &&
              track.groups.size() == 2 && !track.groups[0].positioned &&
              !track.groups[1].positioned,
              "unreliable extent falls back to a grouped list with no positioned track");
        bool noPositions = true;
        std::size_t clusterHits = 0;
        for (const auto& group : track.groups) {
            for (const auto& cluster : group.clusters) {
                if (cluster.position.has_value()) noPositions = false;
                clusterHits += cluster.count;
            }
        }
        check(noPositions && track.totalHits == 3 && clusterHits == 3,
              "grouped list exposes every hit without inventing a track position");
        check(!markerPosition(100.0, 100.0, unreliable),
              "markerPosition refuses an unreliable extent");
        check(!destinationScrollOffset(100.0, unreliable, ScrollPlacement{600.0, 0.5}),
              "destination offset refuses an unreliable extent");
        check(!selectedDestinationScrollOffset(track, 0, 0, unreliable, ScrollPlacement{600.0, 0.5}),
              "selected destination refuses an unreliable extent");
    }
    {
        const ContentExtent zeroHeight{true, 0.0, 0.0};
        const std::vector<MarkerHit> hits = {MarkerHit{1, 0, 100.0}};
        check(!markerPosition(100.0, 100.0, zeroHeight) &&
              buildMarkerTrack(hits, 100.0, zeroHeight).presentation == MarkerPresentation::GroupedList,
              "zero content height is treated as an unreliable extent");
        const ContentExtent extent{true, 0.0, 1000.0};
        check(!markerPosition(100.0, 0.0, extent) &&
              buildMarkerTrack(hits, 0.0, extent).presentation == MarkerPresentation::GroupedList,
              "zero track height yields no positions");
    }
    {
        // Many hits with no reliable extent never become a global percentage.
        std::vector<MarkerHit> many;
        for (Id id = 1; id <= 64; ++id) many.push_back(MarkerHit{id, 1, static_cast<double>(id * 10)});
        const ContentExtent unknown{false, 0.0, 0.0};
        const MarkerTrack grouped = buildMarkerTrack(many, 1000.0, unknown);
        bool anyPosition = false;
        for (const auto& group : grouped.groups)
            for (const auto& cluster : group.clusters)
                if (cluster.position) anyPosition = true;
        check(grouped.presentation == MarkerPresentation::GroupedList && !anyPosition &&
              grouped.totalHits == 64 && grouped.clusterCount() == 64,
              "capture count alone never yields positions or a global percentage");
        check(!markerPosition(320.0, 1000.0, unknown),
              "no percentage is extrapolated from the number of captures");

        // With a reliable extent the same kind of hit list is bounded by the track.
        const ContentExtent known{true, 0.0, 640.0};
        const MarkerTrack placed = buildMarkerTrack(many, 100.0, known);
        bool bounded = placed.presentation == MarkerPresentation::SingleTrack &&
                       placed.groups.size() == 1 && !placed.groups[0].clusters.empty();
        double previous = -1.0;
        for (const auto& cluster : placed.groups[0].clusters) {
            if (!cluster.position || *cluster.position < 0.0 || *cluster.position > 100.0 ||
                *cluster.position < previous)
                bounded = false;
            else
                previous = *cluster.position;
        }
        check(bounded && placed.totalHits == 64,
              "reliable extent produces ordered, clamped positions for all hits");
    }
}

int main() {
    std::cout << std::unitbuf;
    testRoleFilters();
    testLiteralDefaultsAndTable();
    testModesCaseWholeWordsOcr();
    testUnicodeSourceSpans();
    testRoleSyntaxLiteral();
    testRegexBehaviourAndSafety();
    testPreviewsExactScenario();
    testPreviewExcerptsAndCrop();
    testMarkerMappingAndResize();
    testMarkerOriginClustersSegments();

    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) {
        std::cout << failures << " FAILED\n";
        return 1;
    }
    std::cout << "ALL PASS\n";
    return 0;
}
