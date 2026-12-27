#pragma once
#include "document.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Feature 27 (search controls by role) and feature 28 (advanced query parsing).
// Pure deterministic document-query model: no desktop, OCR or UI dependencies.
namespace vf {

// ---------------------------------------------------------------------------
// Feature 27: typed roles and query nodes
// ---------------------------------------------------------------------------

enum class ControlRole {
    Text,
    Heading,
    Button,
    CheckBox,
    RadioButton,
    Edit,
    Link,
    Bitmap,
    Slider,
    ComboBox,
    TreeItem,
    Table,
    Unknown,
};

inline std::wstring_view roleDisplayName(ControlRole role) {
    switch (role) {
    case ControlRole::Text: return L"text";
    case ControlRole::Heading: return L"heading";
    case ControlRole::Button: return L"button";
    case ControlRole::CheckBox: return L"checkbox";
    case ControlRole::RadioButton: return L"radio";
    case ControlRole::Edit: return L"edit";
    case ControlRole::Link: return L"link";
    case ControlRole::Bitmap: return L"bitmap";
    case ControlRole::Slider: return L"slider";
    case ControlRole::ComboBox: return L"combobox";
    case ControlRole::TreeItem: return L"treeitem";
    case ControlRole::Table: return L"table";
    case ControlRole::Unknown: return L"unknown";
    }
    return L"unknown";
}

// Roles a query filter can actually restrict to. Other known roles are parsed as role syntax
// but reported as a coverage limitation because no compatible control type can be confirmed.
inline bool roleFilterSupported(ControlRole role) {
    switch (role) {
    case ControlRole::Text:
    case ControlRole::Heading:
    case ControlRole::Button:
    case ControlRole::CheckBox:
    case ControlRole::RadioButton:
    case ControlRole::Edit:
    case ControlRole::Link:
    case ControlRole::Bitmap:
        return true;
    default:
        return false;
    }
}

// Restricts a role filter to nodes with a compatible confirmed control type.
inline bool roleCompatible(ControlRole filter, ControlRole node) {
    return roleFilterSupported(filter) && node == filter;
}

inline std::optional<ControlRole> parseRoleName(std::wstring_view name) {
    std::wstring lower;
    lower.reserve(name.size());
    for (wchar_t c : name)
        lower += (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    if (lower == L"text") return ControlRole::Text;
    if (lower == L"heading") return ControlRole::Heading;
    if (lower == L"button") return ControlRole::Button;
    if (lower == L"checkbox") return ControlRole::CheckBox;
    if (lower == L"radio") return ControlRole::RadioButton;
    if (lower == L"edit") return ControlRole::Edit;
    if (lower == L"link") return ControlRole::Link;
    if (lower == L"bitmap" || lower == L"image") return ControlRole::Bitmap;
    if (lower == L"slider") return ControlRole::Slider;
    if (lower == L"combobox") return ControlRole::ComboBox;
    if (lower == L"treeitem") return ControlRole::TreeItem;
    if (lower == L"table") return ControlRole::Table;
    return std::nullopt;
}

// One searchable node. A structured control carries a confirmed role and its accessible name as
// `block.original`. A visual/OCR block has role Text with roleConfirmed == false. When a provider
// relates a separate label to a control, the label node sets `labelFor` to the control's node id
// (and the control may set `labelledBy` to the label node) so the two stay distinguishable.
struct QueryNode {
    Block block;
    ControlRole role{ControlRole::Text};
    bool roleConfirmed{};
    std::optional<Id> labelFor;    // this node is only a label naming the control `labelFor`
    std::optional<Id> labelledBy;  // provider relation: the label node naming this control
    Id control{};                  // grouping id for exclusions; 0 means the block is its own group
};

inline QueryNode makeQueryNode(Id id, Id pane, std::wstring text,
                               ControlRole role = ControlRole::Text, bool roleConfirmed = false,
                               Id control = 0, Id revision = 1) {
    QueryNode node;
    node.block = makeBlock(id, pane, revision, std::move(text));
    node.role = role;
    node.roleConfirmed = roleConfirmed;
    node.control = control;
    return node;
}

// ---------------------------------------------------------------------------
// Feature 28: query options, parsed terms and the bounded regex engine
// ---------------------------------------------------------------------------

enum class QueryMode { Literal, Regex };

struct QueryOptions {
    QueryMode mode{QueryMode::Literal};
    bool caseSensitive{false};
    bool wholeWords{false};
    bool ocrVariants{false};
    bool advanced{false};
    std::size_t maxPatternLength{256};
    std::size_t maxRegexSteps{200000};
    bool operator==(const QueryOptions&) const = default;
};

inline constexpr std::size_t kMaxQueryTerms = 8;

namespace query_detail {

inline bool isAsciiAlpha(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}
inline bool isAsciiDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

inline std::wstring asciiLower(std::wstring_view value) {
    std::wstring out;
    out.reserve(value.size());
    for (wchar_t c : value)
        out += (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    return out;
}

inline wchar_t lowerChar(wchar_t c) {
    wchar_t out = c;
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, &c, 1, &out, 1, nullptr, nullptr, 0) > 0)
        return out;
    return c;
}

inline std::wstring nfkc(const std::wstring& input) {
    if (input.empty()) return {};
    const int size = NormalizeString(NormalizationKC, input.data(), int(input.size()), nullptr, 0);
    std::wstring out(size > 0 ? static_cast<std::size_t>(size) : input.size(), L'\0');
    const int written = size > 0 ? NormalizeString(NormalizationKC, input.data(), int(input.size()),
                                                   out.data(), int(out.size()))
                                 : 0;
    if (written > 0) out.resize(static_cast<std::size_t>(written));
    else out = input;
    return out;
}

inline std::wstring collapseWhitespace(const std::wstring& input) {
    std::wstring out;
    out.reserve(input.size());
    bool pending = false;
    for (wchar_t c : input) {
        if (whitespace(c)) { pending = !out.empty(); continue; }
        if (pending) out += L' ';
        pending = false;
        out += c;
    }
    return out;
}

// Literal term normalization: case-insensitive reuses the document normalization (NFKC + lower +
// collapsed whitespace); case-sensitive uses NFKC + collapsed whitespace with case preserved.
inline std::wstring normalizeLiteral(const std::wstring& input, bool caseSensitive) {
    if (caseSensitive) return collapseWhitespace(nfkc(input));
    return normalize(input);
}

inline bool isWordChar(wchar_t c) {
    if (c == L'_') return true;
    WORD type{};
    return GetStringTypeW(CT_CTYPE1, &c, 1, &type) &&
           (type & (C1_ALPHA | C1_DIGIT)) != 0;
}

// Case-preserving NFKC normalized text plus the source span of every normalized character.
// Mirrors document_detail::buildNormalization without lowercasing so a case-sensitive query can
// still map composed/decomposed Unicode spans back to the original block.
struct CaseText {
    std::wstring text;
    std::vector<SourceSpan> spans;
};

inline std::wstring normalizeUnitPreservingCase(const std::wstring& unit,
                                                std::vector<SourceSpan>& spans,
                                                std::uint32_t begin, std::uint32_t end) {
    const std::wstring value = nfkc(unit);
    for (std::size_t i = 0; i < value.size(); ++i) spans.push_back({begin, end});
    return value;
}

inline CaseText buildCaseText(const std::wstring& original) {
    CaseText out;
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
        if (document_detail::highSurrogate(original[i]) && i + 1 < original.size() &&
            document_detail::lowSurrogate(original[i + 1])) i += 2;
        else ++i;
        while (i < original.size() && document_detail::combiningMark(original[i])) ++i;
        result += normalizeUnitPreservingCase(original.substr(start, i - start), mapped,
                                              static_cast<std::uint32_t>(start),
                                              static_cast<std::uint32_t>(i));
    }
    const std::wstring target = collapseWhitespace(nfkc(original));
    if (result == target) {
        out.text = std::move(result);
        out.spans = std::move(mapped);
    } else {
        // Rare context-sensitive normalization: keep the whole-string result and derive a
        // monotonic prefix mapping so no text is lost.
        out.text = target;
        std::size_t covered = 0;
        for (std::size_t end = 1; end <= original.size() && covered < out.text.size(); ++end) {
            const std::wstring prefix = collapseWhitespace(nfkc(original.substr(0, end)));
            while (covered < prefix.size() && covered < out.text.size()) {
                out.spans.push_back({static_cast<std::uint32_t>(end - 1),
                                     static_cast<std::uint32_t>(end)});
                ++covered;
            }
        }
        while (out.spans.size() < out.text.size())
            out.spans.push_back({static_cast<std::uint32_t>(original.size()),
                                 static_cast<std::uint32_t>(original.size())});
    }
    return out;
}

inline std::optional<SourceSpan> spanFromSpans(const std::vector<SourceSpan>& spans,
                                               std::uint32_t begin, std::uint32_t end) {
    if (begin >= end || end > spans.size()) return std::nullopt;
    const SourceSpan& first = spans[begin];
    const SourceSpan& last = spans[end - 1];
    if (first.end <= first.begin || last.end <= last.begin || first.begin > last.end)
        return std::nullopt;
    return SourceSpan{first.begin, last.end};
}

// --- bounded regex engine ---------------------------------------------------
// A small regular-expression subset compiled once into an NFA program and simulated with an
// explicit step budget. No backtracking and no unbounded recursion: every closure and step is
// charged to a shared budget, so a pathological pattern cannot hang the editor.

struct RegexClass {
    bool negate{};
    std::vector<std::pair<wchar_t, wchar_t>> ranges;
    bool matches(wchar_t c) const {
        bool hit = false;
        for (const auto& range : ranges) {
            if (c >= range.first && c <= range.second) { hit = true; break; }
        }
        return negate ? !hit : hit;
    }
};

enum class RegexOp : std::uint8_t { Char, Split, Jmp, Match, AnchorStart, AnchorEnd };

struct RegexInst {
    RegexOp op{RegexOp::Match};
    RegexClass cls;
    int x{-1};
    int y{-1};
};

struct RegexProgram {
    std::vector<RegexInst> code;
    std::wstring source;
    bool valid{};
};

struct RegexNode {
    enum class Kind { Empty, Char, Concat, Alt, Repeat, AnchorStart, AnchorEnd };
    Kind kind{Kind::Empty};
    RegexClass cls;
    std::vector<int> children;
    int min{1};
    int max{1};
};

class RegexParser {
public:
    RegexParser(const std::wstring& pattern, bool caseSensitive)
        : pattern_(pattern), caseSensitive_(caseSensitive) {}

    bool compile(RegexProgram& program, std::wstring& error) {
        nodes_.clear();
        pos_ = 0;
        failed_ = false;
        error_.clear();
        const int root = parseAlt();
        if (failed_) { error = error_; return false; }
        if (pos_ < pattern_.size()) {
            error = L"unmatched ')' at position " + std::to_wstring(pos_ + 1);
            return false;
        }
        program = RegexProgram{};
        if (!emitNode(root, program, error)) {
            program = RegexProgram{};
            return false;
        }
        RegexInst match;
        match.op = RegexOp::Match;
        program.code.push_back(match);
        program.source = pattern_;
        program.valid = true;
        return true;
    }

private:
    static constexpr std::size_t maxNodes = 2048;
    static constexpr std::size_t maxProgram = 8192;
    static constexpr int maxRepeat = 64;

    void fail(std::wstring message) {
        if (!failed_) { failed_ = true; error_ = std::move(message); }
    }

    int makeNode(RegexNode::Kind kind) {
        if (failed_) return -1;
        if (nodes_.size() >= maxNodes) { fail(L"pattern too complex"); return -1; }
        nodes_.push_back(RegexNode{});
        nodes_.back().kind = kind;
        return static_cast<int>(nodes_.size() - 1);
    }

    int parseAlt() {
        int left = parseConcat();
        while (!failed_ && pos_ < pattern_.size() && pattern_[pos_] == L'|') {
            ++pos_;
            const int right = parseConcat();
            if (failed_) return -1;
            const int parent = makeNode(RegexNode::Kind::Alt);
            if (failed_) return -1;
            nodes_[static_cast<std::size_t>(parent)].children.push_back(left);
            nodes_[static_cast<std::size_t>(parent)].children.push_back(right);
            left = parent;
        }
        return left;
    }

    int parseConcat() {
        std::vector<int> items;
        while (!failed_ && pos_ < pattern_.size() && pattern_[pos_] != L'|' &&
               pattern_[pos_] != L')') {
            const int item = parseRepeat();
            if (failed_) return -1;
            if (item >= 0) items.push_back(item);
        }
        if (failed_) return -1;
        if (items.empty()) return makeNode(RegexNode::Kind::Empty);
        if (items.size() == 1) return items[0];
        const int parent = makeNode(RegexNode::Kind::Concat);
        if (failed_) return -1;
        nodes_[static_cast<std::size_t>(parent)].children = std::move(items);
        return parent;
    }

    int parseRepeat() {
        int atom = parseAtom();
        if (failed_ || atom < 0) return -1;
        if (pos_ >= pattern_.size()) return atom;
        const wchar_t c = pattern_[pos_];
        int min = 1, max = 1;
        bool quantified = false;
        if (c == L'*') { min = 0; max = -1; quantified = true; ++pos_; }
        else if (c == L'+') { min = 1; max = -1; quantified = true; ++pos_; }
        else if (c == L'?') { min = 0; max = 1; quantified = true; ++pos_; }
        else if (c == L'{') {
            const std::size_t save = pos_;
            ++pos_;
            if (pos_ < pattern_.size() && isAsciiDigit(pattern_[pos_])) {
                int lo = 0;
                while (pos_ < pattern_.size() && isAsciiDigit(pattern_[pos_])) {
                    lo = lo * 10 + (pattern_[pos_] - L'0');
                    if (lo > maxRepeat) { fail(L"repetition count too large"); return -1; }
                    ++pos_;
                }
                int hi = lo;
                if (pos_ < pattern_.size() && pattern_[pos_] == L',') {
                    ++pos_;
                    if (pos_ < pattern_.size() && isAsciiDigit(pattern_[pos_])) {
                        hi = 0;
                        while (pos_ < pattern_.size() && isAsciiDigit(pattern_[pos_])) {
                            hi = hi * 10 + (pattern_[pos_] - L'0');
                            if (hi > maxRepeat) { fail(L"repetition count too large"); return -1; }
                            ++pos_;
                        }
                    } else {
                        hi = -1;
                    }
                }
                if (pos_ >= pattern_.size() || pattern_[pos_] != L'}') {
                    fail(L"invalid repetition at position " + std::to_wstring(save + 1));
                    return -1;
                }
                ++pos_;
                if (hi != -1 && hi < lo) {
                    fail(L"invalid repetition range at position " + std::to_wstring(save + 1));
                    return -1;
                }
                min = lo;
                max = hi;
                quantified = true;
            } else {
                pos_ = save;  // '{' is an ordinary literal when not followed by digits
            }
        }
        if (!quantified) return atom;
        const int repeated = makeNode(RegexNode::Kind::Repeat);
        if (failed_) return -1;
        nodes_[static_cast<std::size_t>(repeated)].children.push_back(atom);
        nodes_[static_cast<std::size_t>(repeated)].min = min;
        nodes_[static_cast<std::size_t>(repeated)].max = max;
        if (pos_ < pattern_.size()) {
            const wchar_t next = pattern_[pos_];
            if (next == L'*' || next == L'+' || next == L'?') {
                fail(L"unexpected quantifier at position " + std::to_wstring(pos_ + 1));
                return -1;
            }
        }
        return repeated;
    }

    static void addShorthand(RegexClass& cls, wchar_t kind) {
        auto add = [&](wchar_t lo, wchar_t hi) { cls.ranges.push_back({lo, hi}); };
        switch (kind) {
        case L'd':
            add(L'0', L'9');
            break;
        case L'D':
            add(static_cast<wchar_t>(0), static_cast<wchar_t>(L'0' - 1));
            add(static_cast<wchar_t>(L'9' + 1), static_cast<wchar_t>(0xFFFF));
            break;
        case L'w':
            add(L'0', L'9');
            add(L'A', L'Z');
            add(L'a', L'z');
            add(L'_', L'_');
            break;
        case L'W':
            add(static_cast<wchar_t>(0), static_cast<wchar_t>(L'0' - 1));
            add(static_cast<wchar_t>(L'9' + 1), static_cast<wchar_t>(L'A' - 1));
            add(static_cast<wchar_t>(L'Z' + 1), static_cast<wchar_t>(L'_' - 1));
            add(static_cast<wchar_t>(L'_' + 1), static_cast<wchar_t>(L'a' - 1));
            add(static_cast<wchar_t>(L'z' + 1), static_cast<wchar_t>(0xFFFF));
            break;
        case L's':
            add(L' ', L' ');
            add(static_cast<wchar_t>(9), static_cast<wchar_t>(13));
            break;
        case L'S':
            add(static_cast<wchar_t>(0), static_cast<wchar_t>(8));
            add(static_cast<wchar_t>(14), static_cast<wchar_t>(L' ' - 1));
            add(static_cast<wchar_t>(L' ' + 1), static_cast<wchar_t>(0xFFFF));
            break;
        default:
            break;
        }
    }

    int parseEscape() {
        const std::size_t start = pos_;
        ++pos_;
        if (pos_ >= pattern_.size()) {
            fail(L"trailing backslash at position " + std::to_wstring(start + 1));
            return -1;
        }
        const wchar_t e = pattern_[pos_++];
        if (e == L'd' || e == L'D' || e == L'w' || e == L'W' || e == L's' || e == L'S') {
            const int node = makeNode(RegexNode::Kind::Char);
            if (failed_) return -1;
            addShorthand(nodes_[static_cast<std::size_t>(node)].cls, e);
            return node;
        }
        wchar_t literal = 0;
        if (e == L'n') literal = L'\n';
        else if (e == L't') literal = L'\t';
        else if (e == L'r') literal = L'\r';
        else if (isAsciiAlpha(e) || isAsciiDigit(e)) {
            fail(L"unsupported escape '\\" + std::wstring(1, e) + L"' at position " +
                 std::to_wstring(start + 1));
            return -1;
        } else {
            literal = e;
        }
        const int node = makeNode(RegexNode::Kind::Char);
        if (failed_) return -1;
        const wchar_t ch = caseSensitive_ ? literal : lowerChar(literal);
        nodes_[static_cast<std::size_t>(node)].cls.ranges.push_back({ch, ch});
        return node;
    }

    bool parseClassLiteral(wchar_t& out, std::size_t open) {
        if (pos_ >= pattern_.size()) {
            fail(L"unterminated character class at position " + std::to_wstring(open + 1));
            return false;
        }
        const wchar_t c = pattern_[pos_];
        if (c == L'\\') {
            ++pos_;
            if (pos_ >= pattern_.size()) {
                fail(L"trailing backslash at position " + std::to_wstring(pos_));
                return false;
            }
            const wchar_t e = pattern_[pos_++];
            if (e == L'd' || e == L'D' || e == L'w' || e == L'W' || e == L's' || e == L'S' ||
                isAsciiAlpha(e) || isAsciiDigit(e)) {
                fail(L"invalid character class range at position " + std::to_wstring(open + 1));
                return false;
            }
            out = e;
            return true;
        }
        if (c == L']') {
            fail(L"invalid character class range at position " + std::to_wstring(open + 1));
            return false;
        }
        ++pos_;
        out = c;
        return true;
    }

    int parseClass() {
        const std::size_t open = pos_;
        ++pos_;
        RegexClass cls;
        if (pos_ < pattern_.size() && pattern_[pos_] == L'^') {
            cls.negate = true;
            ++pos_;
        }
        auto finish = [&]() -> int {
            ++pos_;  // ']'
            if (!caseSensitive_) {
                for (auto& range : cls.ranges) {
                    range.first = lowerChar(range.first);
                    range.second = lowerChar(range.second);
                    if (range.first > range.second) std::swap(range.first, range.second);
                }
            }
            const int node = makeNode(RegexNode::Kind::Char);
            if (failed_) return -1;
            nodes_[static_cast<std::size_t>(node)].cls = std::move(cls);
            return node;
        };
        bool first = true;
        while (pos_ < pattern_.size()) {
            const wchar_t c = pattern_[pos_];
            if (c == L']' && !first) return finish();
            first = false;
            if (c == L'\\') {
                ++pos_;
                if (pos_ >= pattern_.size()) {
                    fail(L"trailing backslash at position " + std::to_wstring(pos_));
                    return -1;
                }
                const wchar_t e = pattern_[pos_];
                if (e == L'd' || e == L'D' || e == L'w' || e == L'W' || e == L's' || e == L'S') {
                    ++pos_;
                    addShorthand(cls, e);
                    continue;
                }
                if (isAsciiAlpha(e) || isAsciiDigit(e)) {
                    fail(L"unsupported escape '\\" + std::wstring(1, e) + L"' at position " +
                         std::to_wstring(pos_));
                    return -1;
                }
                ++pos_;
                const wchar_t low = e;
                if (pos_ + 1 < pattern_.size() && pattern_[pos_] == L'-' &&
                    pattern_[pos_ + 1] != L']') {
                    ++pos_;
                    wchar_t high = 0;
                    if (!parseClassLiteral(high, open)) return -1;
                    if (low > high) {
                        fail(L"invalid character class range at position " +
                             std::to_wstring(open + 1));
                        return -1;
                    }
                    cls.ranges.push_back({low, high});
                } else {
                    cls.ranges.push_back({low, low});
                }
                continue;
            }
            if (c == L'-') {
                ++pos_;
                cls.ranges.push_back({L'-', L'-'});
                continue;
            }
            const wchar_t low = c;
            ++pos_;
            if (pos_ + 1 < pattern_.size() && pattern_[pos_] == L'-' &&
                pattern_[pos_ + 1] != L']') {
                ++pos_;
                wchar_t high = 0;
                if (!parseClassLiteral(high, open)) return -1;
                if (low > high) {
                    fail(L"invalid character class range at position " +
                         std::to_wstring(open + 1));
                    return -1;
                }
                cls.ranges.push_back({low, high});
            } else {
                cls.ranges.push_back({low, low});
            }
        }
        fail(L"unterminated character class at position " + std::to_wstring(open + 1));
        return -1;
    }

    int parseAtom() {
        if (pos_ >= pattern_.size()) return makeNode(RegexNode::Kind::Empty);
        const wchar_t c = pattern_[pos_];
        if (c == L'(') {
            if (pos_ + 1 < pattern_.size() && pattern_[pos_ + 1] == L'?') {
                fail(L"unsupported group syntax at position " + std::to_wstring(pos_ + 1));
                return -1;
            }
            const std::size_t open = pos_;
            ++pos_;
            const int inner = parseAlt();
            if (failed_) return -1;
            if (pos_ >= pattern_.size() || pattern_[pos_] != L')') {
                fail(L"unterminated group at position " + std::to_wstring(open + 1));
                return -1;
            }
            ++pos_;
            return inner;
        }
        if (c == L'[') return parseClass();
        if (c == L'.') {
            ++pos_;
            const int node = makeNode(RegexNode::Kind::Char);
            if (failed_) return -1;
            nodes_[static_cast<std::size_t>(node)].cls.ranges.push_back(
                {static_cast<wchar_t>(0), static_cast<wchar_t>(9)});
            nodes_[static_cast<std::size_t>(node)].cls.ranges.push_back(
                {static_cast<wchar_t>(11), static_cast<wchar_t>(0xFFFF)});
            return node;
        }
        if (c == L'^') { ++pos_; return makeNode(RegexNode::Kind::AnchorStart); }
        if (c == L'$') { ++pos_; return makeNode(RegexNode::Kind::AnchorEnd); }
        if (c == L'*' || c == L'+' || c == L'?') {
            fail(L"unexpected quantifier at position " + std::to_wstring(pos_ + 1));
            return -1;
        }
        if (c == L'\\') return parseEscape();
        ++pos_;
        const int node = makeNode(RegexNode::Kind::Char);
        if (failed_) return -1;
        const wchar_t ch = caseSensitive_ ? c : lowerChar(c);
        nodes_[static_cast<std::size_t>(node)].cls.ranges.push_back({ch, ch});
        return node;
    }

    bool pushInst(RegexProgram& program, const RegexInst& inst, std::wstring& error) {
        if (program.code.size() >= maxProgram) {
            error = L"pattern too complex";
            return false;
        }
        program.code.push_back(inst);
        return true;
    }

    bool emitNode(int index, RegexProgram& program, std::wstring& error) {
        if (index < 0 || static_cast<std::size_t>(index) >= nodes_.size()) {
            error = L"pattern too complex";
            return false;
        }
        const RegexNode& node = nodes_[static_cast<std::size_t>(index)];
        switch (node.kind) {
        case RegexNode::Kind::Empty:
            return true;
        case RegexNode::Kind::Char: {
            RegexInst inst;
            inst.op = RegexOp::Char;
            inst.cls = node.cls;
            return pushInst(program, inst, error);
        }
        case RegexNode::Kind::AnchorStart: {
            RegexInst inst;
            inst.op = RegexOp::AnchorStart;
            return pushInst(program, inst, error);
        }
        case RegexNode::Kind::AnchorEnd: {
            RegexInst inst;
            inst.op = RegexOp::AnchorEnd;
            return pushInst(program, inst, error);
        }
        case RegexNode::Kind::Concat:
            for (int child : node.children)
                if (!emitNode(child, program, error)) return false;
            return true;
        case RegexNode::Kind::Alt: {
            std::vector<std::size_t> jumps;
            std::size_t previousSplit = 0;
            bool hasPreviousSplit = false;
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                const bool last = i + 1 == node.children.size();
                if (!last) {
                    if (hasPreviousSplit)
                        program.code[previousSplit].y = static_cast<int>(program.code.size());
                    const std::size_t split = program.code.size();
                    RegexInst inst;
                    inst.op = RegexOp::Split;
                    inst.x = static_cast<int>(split + 1);
                    inst.y = -1;
                    if (!pushInst(program, inst, error)) return false;
                    if (!emitNode(node.children[i], program, error)) return false;
                    const std::size_t jmp = program.code.size();
                    RegexInst jump;
                    jump.op = RegexOp::Jmp;
                    jump.x = -1;
                    if (!pushInst(program, jump, error)) return false;
                    jumps.push_back(jmp);
                    previousSplit = split;
                    hasPreviousSplit = true;
                } else {
                    if (hasPreviousSplit)
                        program.code[previousSplit].y = static_cast<int>(program.code.size());
                    if (!emitNode(node.children[i], program, error)) return false;
                }
            }
            for (std::size_t jmp : jumps)
                program.code[jmp].x = static_cast<int>(program.code.size());
            return true;
        }
        case RegexNode::Kind::Repeat: {
            if (node.children.empty()) return true;
            const int child = node.children[0];
            for (int k = 0; k < node.min; ++k)
                if (!emitNode(child, program, error)) return false;
            if (node.max < 0) {
                const std::size_t split = program.code.size();
                RegexInst inst;
                inst.op = RegexOp::Split;
                inst.x = static_cast<int>(split + 1);
                inst.y = -1;
                if (!pushInst(program, inst, error)) return false;
                if (!emitNode(child, program, error)) return false;
                RegexInst jump;
                jump.op = RegexOp::Jmp;
                jump.x = static_cast<int>(split);
                if (!pushInst(program, jump, error)) return false;
                program.code[split].y = static_cast<int>(program.code.size());
            } else {
                for (int k = node.min; k < node.max; ++k) {
                    const std::size_t split = program.code.size();
                    RegexInst inst;
                    inst.op = RegexOp::Split;
                    inst.x = static_cast<int>(split + 1);
                    inst.y = -1;
                    if (!pushInst(program, inst, error)) return false;
                    if (!emitNode(child, program, error)) return false;
                    program.code[split].y = static_cast<int>(program.code.size());
                }
            }
            return true;
        }
        }
        return true;
    }

    std::wstring pattern_;
    bool caseSensitive_{};
    std::vector<RegexNode> nodes_;
    std::size_t pos_{};
    bool failed_{};
    std::wstring error_;
};

struct RegexBudget {
    std::size_t steps{};
    std::size_t limit{};
    bool exhausted{};
};

inline void regexAddThread(const RegexProgram& program, std::vector<int>& list,
                           std::vector<int>& seen, int generation, int startPc,
                           std::size_t pos, std::size_t length, RegexBudget& budget,
                           std::vector<int>& stack) {
    if (budget.exhausted) return;
    stack.clear();
    stack.push_back(startPc);
    while (!stack.empty()) {
        if (++budget.steps > budget.limit) { budget.exhausted = true; return; }
        const int pc = stack.back();
        stack.pop_back();
        if (pc < 0 || static_cast<std::size_t>(pc) >= program.code.size()) continue;
        const std::size_t index = static_cast<std::size_t>(pc);
        if (seen[index] == generation) continue;
        seen[index] = generation;
        const RegexInst& inst = program.code[index];
        switch (inst.op) {
        case RegexOp::Jmp:
            stack.push_back(inst.x);
            break;
        case RegexOp::Split:
            stack.push_back(inst.y);
            stack.push_back(inst.x);
            break;
        case RegexOp::AnchorStart:
            if (pos == 0) stack.push_back(pc + 1);
            break;
        case RegexOp::AnchorEnd:
            if (pos == length) stack.push_back(pc + 1);
            break;
        default:
            list.push_back(pc);
            break;
        }
    }
}

// Longest match starting exactly at `start`, or -1. Returns -1 when the shared budget runs out.
inline long long regexMatchAt(const RegexProgram& program, const std::wstring& text,
                              std::size_t start, RegexBudget& budget) {
    std::vector<int> current, next, seen(program.code.size(), 0), stack;
    int generation = 0;
    regexAddThread(program, current, seen, ++generation, 0, start, text.size(), budget, stack);
    if (budget.exhausted) return -1;
    long long best = -1;
    std::size_t pos = start;
    while (true) {
        bool matched = false;
        for (int pc : current) {
            if (program.code[static_cast<std::size_t>(pc)].op == RegexOp::Match) {
                matched = true;
                break;
            }
        }
        if (matched) best = static_cast<long long>(pos);
        if (pos >= text.size() || current.empty()) break;
        next.clear();
        ++generation;
        const wchar_t ch = text[pos];
        for (int pc : current) {
            if (++budget.steps > budget.limit) { budget.exhausted = true; return -1; }
            const RegexInst& inst = program.code[static_cast<std::size_t>(pc)];
            if (inst.op == RegexOp::Char && inst.cls.matches(ch)) {
                regexAddThread(program, next, seen, generation, pc + 1, pos + 1, text.size(),
                               budget, stack);
                if (budget.exhausted) return -1;
            }
        }
        current.swap(next);
        ++pos;
    }
    return best;
}

// Non-overlapping matches. Zero-length matches are not emitted as highlights (they cannot be
// drawn) but always advance the cursor by one character so forward progress is guaranteed.
inline std::vector<std::pair<std::uint32_t, std::uint32_t>> regexFindAll(
        const RegexProgram& program, const std::wstring& text, RegexBudget& budget) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;
    if (!program.valid || program.code.empty()) return spans;
    std::size_t cursor = 0;
    while (cursor <= text.size() && !budget.exhausted) {
        bool advanced = false;
        for (std::size_t start = cursor; start <= text.size(); ++start) {
            const long long end = regexMatchAt(program, text, start, budget);
            if (budget.exhausted) break;
            if (end < 0) continue;
            const std::size_t matchEnd = static_cast<std::size_t>(end);
            if (matchEnd > start) {
                spans.emplace_back(static_cast<std::uint32_t>(start),
                                   static_cast<std::uint32_t>(matchEnd));
                cursor = matchEnd;
            } else {
                cursor = start + 1;
            }
            advanced = true;
            break;
        }
        if (!advanced) break;
    }
    return spans;
}

inline bool ocrVariantEqual(wchar_t a, wchar_t b) {
    if (a == b) return true;
    auto group = [](wchar_t c) -> int {
        switch (c) {
        case L'0': case L'o': return 1;
        case L'1': case L'l': case L'i': return 2;
        case L'5': case L's': return 3;
        case L'2': case L'z': return 4;
        case L'8': case L'b': return 5;
        case L'6': case L'g': return 6;
        default: return 0;
        }
    };
    const int ga = group(a);
    const int gb = group(b);
    return ga != 0 && ga == gb;
}

inline bool literalWholeWordsOk(const std::wstring& text, std::size_t begin, std::size_t end) {
    if (begin >= end || end > text.size()) return false;
    if (begin > 0 && isWordChar(text[begin - 1]) && isWordChar(text[begin])) return false;
    if (end < text.size() && isWordChar(text[end - 1]) && isWordChar(text[end])) return false;
    return true;
}

inline std::vector<std::pair<std::size_t, std::size_t>> literalFindAll(
        const std::wstring& text, const std::wstring& needle, bool wholeWords, bool ocrVariants) {
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    if (needle.empty() || needle.size() > text.size()) return spans;
    if (!ocrVariants) {
        std::size_t pos = 0;
        while (pos + needle.size() <= text.size()) {
            const std::size_t found = text.find(needle, pos);
            if (found == std::wstring::npos) break;
            if (!wholeWords || literalWholeWordsOk(text, found, found + needle.size()))
                spans.emplace_back(found, found + needle.size());
            pos = found + needle.size();
        }
        return spans;
    }
    std::size_t i = 0;
    while (i + needle.size() <= text.size()) {
        bool equal = true;
        for (std::size_t k = 0; k < needle.size(); ++k) {
            if (!ocrVariantEqual(text[i + k], needle[k])) { equal = false; break; }
        }
        if (equal && (!wholeWords || literalWholeWordsOk(text, i, i + needle.size()))) {
            spans.emplace_back(i, i + needle.size());
            i += needle.size();
        } else {
            ++i;
        }
    }
    return spans;
}

}  // namespace query_detail

struct QueryTerm {
    bool exclude{};
    bool phrase{};
    bool hasRole{};
    bool unsupportedRole{};
    ControlRole role{ControlRole::Unknown};
    std::wstring roleName;
    std::wstring text;     // literal text as understood from the query (unquoted, original case)
    std::wstring needle;   // normalized literal used for matching
    bool operator==(const QueryTerm&) const = default;
};

struct ParsedQuery {
    std::wstring raw;
    QueryOptions options;
    std::vector<QueryTerm> terms;
    query_detail::RegexProgram regex;
    std::wstring error;                    // inline pattern/syntax error; empty when valid
    std::vector<std::wstring> limitations; // unsupported roles, truncated input, etc.
    bool valid() const { return error.empty(); }
    bool hasIncludes() const {
        for (const auto& term : terms)
            if (!term.exclude) return true;
        return false;
    }
};

inline ParsedQuery parseQuery(const std::wstring& raw, QueryOptions options = {}) {
    ParsedQuery query;
    query.raw = raw;
    query.options = options;

    auto makeTerm = [&](QueryTerm term) {
        term.needle = query_detail::normalizeLiteral(term.text, options.caseSensitive);
        query.terms.push_back(std::move(term));
    };

    if (options.mode == QueryMode::Regex) {
        // Compile once here; searching reuses the compiled program for this query revision.
        const std::wstring pattern = query_detail::nfkc(raw);
        query.regex.source = pattern;
        if (pattern.size() > options.maxPatternLength) {
            query.error = L"pattern too long (" + std::to_wstring(pattern.size()) +
                          L" characters, limit " + std::to_wstring(options.maxPatternLength) + L")";
            return query;
        }
        if (pattern.empty()) {
            query.regex.valid = true;
            return query;
        }
        std::wstring error;
        query_detail::RegexParser parser(pattern, options.caseSensitive);
        if (!parser.compile(query.regex, error)) {
            query.error = error;
            return query;
        }
        return query;
    }

    if (!options.advanced) {
        // Ordinary input is one literal string: metacharacters, quotes, colons, backslashes and
        // leading dashes carry no special meaning.
        QueryTerm term;
        term.text = raw;
        makeTerm(std::move(term));
        return query;
    }

    // Advanced literal parsing: quoted phrases, role filters and `-` exclusions.
    const std::size_t n = raw.size();
    std::size_t i = 0;
    bool truncated = false;
    auto skipWhitespace = [&]() { while (i < n && whitespace(raw[i])) ++i; };
    auto readQuoted = [&]() -> std::wstring {
        ++i;  // opening quote
        std::wstring out;
        while (i < n) {
            const wchar_t c = raw[i];
            if (c == L'\\' && i + 1 < n && (raw[i + 1] == L'"' || raw[i + 1] == L'\\')) {
                out += raw[i + 1];
                i += 2;
                continue;
            }
            if (c == L'"') { ++i; return out; }
            out += c;
            ++i;
        }
        return out;  // unterminated quote: the rest of the input stays literal
    };
    auto readUnquoted = [&]() -> std::wstring {
        std::wstring out;
        while (i < n && !whitespace(raw[i])) { out += raw[i]; ++i; }
        return out;
    };
    while (true) {
        skipWhitespace();
        if (i >= n) break;
        if (query.terms.size() >= kMaxQueryTerms) { truncated = true; break; }
        QueryTerm term;
        if (raw[i] == L'-' && i + 1 < n && !whitespace(raw[i + 1])) {
            term.exclude = true;
            ++i;
        }
        std::size_t probe = i;
        while (probe < n && query_detail::isAsciiAlpha(raw[probe])) ++probe;
        if (probe > i && probe < n && raw[probe] == L':') {
            const std::wstring_view candidate(raw.data() + i, probe - i);
            if (const auto role = parseRoleName(candidate)) {
                term.hasRole = true;
                term.role = *role;
                term.roleName = query_detail::asciiLower(candidate);
                term.unsupportedRole = !roleFilterSupported(*role);
                i = probe + 1;
                if (term.unsupportedRole) {
                    query.limitations.push_back(L"unsupported role filter '" + term.roleName +
                        L"': no compatible control type is modeled, so matches cannot be confirmed");
                }
            }
        }
        if (i < n && raw[i] == L'"') {
            term.phrase = true;
            term.text = readQuoted();
        } else if (term.hasRole && i < n && raw[i] == L':') {
            // `role::value`: keep the extra colon literal.
            ++i;
            term.text = readUnquoted();
        } else {
            term.text = readUnquoted();
        }
        makeTerm(std::move(term));
    }
    if (truncated)
        query.limitations.push_back(L"query truncated to " + std::to_wstring(kMaxQueryTerms) +
                                    L" terms");
    return query;
}

struct QueryHit {
    Id node{};
    Id block{};
    Id pane{};
    Id control{};
    std::uint32_t begin{}, end{};  // half-open span in the normalized searchable text
    SourceSpan source{};           // matching span in the original block spelling
    std::wstring matched;          // original source spelling of the match
    std::wstring label;            // original label retained for preview
    ControlRole role{ControlRole::Unknown};
    bool roleConfirmed{};
    bool labelOfControl{};             // node is only a label naming a related control
    std::optional<Id> relatedControl;  // control node this label names, when known
    bool operator==(const QueryHit&) const = default;
};

struct QueryResult {
    std::vector<QueryHit> hits;
    bool regexBudgetExceeded{};
    std::vector<std::wstring> limitations;
};

inline QueryResult searchQuery(const ParsedQuery& query, const std::vector<QueryNode>& nodes) {
    QueryResult result;
    result.limitations = query.limitations;
    if (!query.valid()) return result;

    struct NodeView {
        const std::wstring* text{};
        const std::vector<SourceSpan>* spans{};
    };
    std::vector<query_detail::CaseText> caseTexts;
    std::vector<NodeView> views(nodes.size());
    if (query.options.caseSensitive) {
        caseTexts.reserve(nodes.size());
        for (const auto& node : nodes)
            caseTexts.push_back(query_detail::buildCaseText(node.block.original));
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            views[i].text = &caseTexts[i].text;
            views[i].spans = &caseTexts[i].spans;
        }
    } else {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            views[i].text = &nodes[i].block.normalized;
            views[i].spans = &nodes[i].block.sourceSpans;
        }
    }

    std::unordered_set<std::string> emitted;
    auto addHit = [&](std::size_t nodeIndex, std::uint32_t begin, std::uint32_t end) {
        const QueryNode& node = nodes[nodeIndex];
        const std::string key = std::to_string(node.block.id) + ":" + std::to_string(begin) +
                                ":" + std::to_string(end);
        if (!emitted.insert(key).second) return;
        QueryHit hit;
        hit.node = node.block.id;
        hit.block = node.block.id;
        hit.pane = node.block.pane;
        hit.control = node.control ? node.control : node.block.id;
        hit.begin = begin;
        hit.end = end;
        const auto span = query_detail::spanFromSpans(*views[nodeIndex].spans, begin, end);
        if (span) hit.source = *span;
        else hit.source = SourceSpan{begin, end};
        if (hit.source.end <= node.block.original.size() &&
            hit.source.end >= hit.source.begin) {
            hit.matched = node.block.original.substr(hit.source.begin,
                                                     hit.source.end - hit.source.begin);
        }
        hit.label = node.block.original;
        hit.role = node.role;
        hit.roleConfirmed = node.roleConfirmed;
        hit.labelOfControl = node.labelFor.has_value();
        hit.relatedControl = node.labelFor;
        result.hits.push_back(std::move(hit));
    };

    if (query.options.mode == QueryMode::Regex) {
        if (!query.regex.valid || query.regex.source.empty()) return result;
        query_detail::RegexBudget budget;
        budget.limit = query.options.maxRegexSteps;
        for (std::size_t i = 0; i < nodes.size() && !budget.exhausted; ++i) {
            const auto spans = query_detail::regexFindAll(query.regex, *views[i].text, budget);
            for (const auto& span : spans) {
                if (query.options.wholeWords &&
                    !query_detail::literalWholeWordsOk(*views[i].text, span.first, span.second))
                    continue;
                addHit(i, span.first, span.second);
            }
        }
        result.regexBudgetExceeded = budget.exhausted;
        return result;
    }

    std::vector<const QueryTerm*> includes;
    std::vector<const QueryTerm*> excludes;
    for (const auto& term : query.terms) {
        if (term.exclude) excludes.push_back(&term);
        else includes.push_back(&term);
    }
    if (includes.empty()) return result;

    auto findTermMatches = [&](const QueryTerm& term, const std::wstring& text) {
        return query_detail::literalFindAll(text, term.needle, query.options.wholeWords,
                                            query.options.ocrVariants);
    };

    // A unit is one block, or all blocks grouped under the same control id within a pane.
    // Exclusions and AND'ed include terms are evaluated within that unit only.
    std::vector<std::vector<std::size_t>> groups;
    std::unordered_map<std::string, std::size_t> groupIndex;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Id controlKey = nodes[i].control ? nodes[i].control : nodes[i].block.id;
        const std::string key = std::to_string(nodes[i].block.pane) + ":" +
                                std::to_string(controlKey);
        const auto inserted = groupIndex.emplace(key, groups.size());
        if (inserted.second) groups.emplace_back();
        groups[inserted.first->second].push_back(i);
    }

    struct Pending {
        std::size_t nodeIndex{};
        std::pair<std::size_t, std::size_t> span{};
    };
    for (const auto& group : groups) {
        bool excluded = false;
        for (const QueryTerm* term : excludes) {
            if (term->unsupportedRole || term->needle.empty()) continue;
            for (std::size_t nodeIndex : group) {
                if (!findTermMatches(*term, *views[nodeIndex].text).empty()) {
                    excluded = true;
                    break;
                }
            }
            if (excluded) break;
        }
        if (excluded) continue;

        std::vector<Pending> pending;
        bool satisfiedAll = true;
        for (const QueryTerm* term : includes) {
            if (term->unsupportedRole || term->needle.empty()) {
                satisfiedAll = false;
                break;
            }
            bool matchedAny = false;
            for (std::size_t nodeIndex : group) {
                const QueryNode& node = nodes[nodeIndex];
                if (term->hasRole) {
                    if (!node.roleConfirmed || node.labelFor.has_value() ||
                        !roleCompatible(term->role, node.role))
                        continue;
                }
                const auto matches = findTermMatches(*term, *views[nodeIndex].text);
                for (const auto& span : matches) {
                    pending.push_back({nodeIndex, span});
                    matchedAny = true;
                }
            }
            if (!matchedAny) { satisfiedAll = false; break; }
        }
        if (!satisfiedAll) continue;
        for (const Pending& item : pending) {
            addHit(item.nodeIndex, static_cast<std::uint32_t>(item.span.first),
                   static_cast<std::uint32_t>(item.span.second));
        }
    }
    return result;
}

// Holds the parsed/compiled query for one editor revision. Re-parsing (and regex compilation)
// happens only when the raw query or options change; repeated searches reuse the compiled form.
class QueryEngine {
public:
    QueryEngine() = default;
    std::size_t setQuery(const std::wstring& raw, QueryOptions options = {}) {
        if (revision_ != 0 && query_.raw == raw && query_.options == options) return revision_;
        query_ = parseQuery(raw, options);
        ++revision_;
        ++compileCount_;
        return revision_;
    }
    const ParsedQuery& parsed() const { return query_; }
    std::size_t revision() const { return revision_; }
    std::size_t compileCount() const { return compileCount_; }
    QueryResult search(const std::vector<QueryNode>& nodes) const {
        return searchQuery(query_, nodes);
    }

private:
    ParsedQuery query_;
    std::size_t revision_{};
    std::size_t compileCount_{};
};

}  // namespace vf
