#pragma once
#include "document.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace vf {

// Feature 25 - reading order and phrase boundaries for OCR words.
//
// Words are grouped into visual lines by vertical overlap and baseline distance relative to the
// median text height. A horizontal gutter is only accepted when it persists across several
// lines, after which lines are split into columns. Full-width headings are tracked separately.
// Cells, unrelated controls, separate panels, headings and paragraph breaks are hard phrase
// boundaries; a wrapped line in the same paragraph is a soft break that matches a space across
// it and yields one rectangle per line. End-of-line hyphens keep the literal spelling and can
// also be tried joined while preserving the original source word mapping.

struct ReadingWord {
    std::wstring text;
    Box bounds;
    Id panel{};      // separate panels never share lines or phrases
    Id cell{};       // nonzero: table cell identity (hard phrase boundary)
    Id control{};    // nonzero: control identity (unrelated controls are hard boundaries)
    Id paragraph{};  // nonzero: explicit paragraph identity for soft-wrap decisions
    bool heading{};  // full-width heading, tracked separately and hard-bounded
};

struct ReadingOptions {
    std::size_t minGutterLines{2};   // a gutter must persist across this many lines
    double gutterWidthFactor{1.5};   // minimum gutter width in median text heights
    double lineOverlapRatio{0.5};    // vertical overlap fraction for same-line membership
    double baselineTolerance{0.45};  // max center distance in median text heights
    double paragraphGapFactor{0.9};  // max vertical gap (median heights) inside a paragraph
    double headingWidthRatio{0.85};  // width fraction of content width -> full-width heading
};

struct ReadingGutter {
    double left{}, right{};          // empty horizontal strip between columns
    std::size_t supportingLines{};
};

struct OcrLine {
    std::vector<std::size_t> words;  // indices into the input words, x order
    std::wstring text;               // words joined by single spaces (original spelling)
    Box bounds;
    double baseline{};
    Id panel{}, cell{}, control{}, paragraph{};
    bool heading{};
    bool fullWidth{};
    int column{};
    std::size_t section{};
};

enum class LineJoinKind { Hard, SoftWrap, Hyphenated };

struct LineLink {
    std::size_t before{}, after{};   // indices into ReadingLayout::lines
    LineJoinKind kind{LineJoinKind::Hard};
    bool joinable() const { return kind != LineJoinKind::Hard; }
};

struct ReadingLayout {
    std::vector<OcrLine> lines;          // reading order
    std::vector<LineLink> links;         // links[i] joins lines[i] and lines[i + 1]
    std::vector<std::size_t> headings;   // reading-order indices of full-width headings
    std::vector<ReadingGutter> gutters;  // persistent gutters, left to right
    double medianTextHeight{};
    std::size_t columnCount{1};
};

namespace reading_detail {

inline double centerY(const Box& box) { return box.y + box.height / 2.0; }

inline void finalizeLine(OcrLine& line, const std::vector<ReadingWord>& words) {
    std::sort(line.words.begin(), line.words.end(), [&](std::size_t a, std::size_t b) {
        if (words[a].bounds.x != words[b].bounds.x) return words[a].bounds.x < words[b].bounds.x;
        return a < b;
    });
    line.text.clear();
    bool first = true;
    double baselineSum = 0.0;
    for (std::size_t index : line.words) {
        if (!first) line.text += L' ';
        first = false;
        line.text += words[index].text;
        line.bounds = unite(line.bounds, words[index].bounds);
        baselineSum += words[index].bounds.y + words[index].bounds.height * 0.8;
    }
    if (!line.words.empty())
        line.baseline = baselineSum / static_cast<double>(line.words.size());
}

inline bool endsWithHyphen(const OcrLine& line) {
    return line.text.size() > 1 && line.text.back() == L'-';
}

}  // namespace reading_detail

inline ReadingLayout buildReadingLayout(const std::vector<ReadingWord>& words,
                                        const ReadingOptions& options = {}) {
    ReadingLayout layout;
    if (words.empty()) return layout;

    // Median text height across the input words.
    std::vector<double> heights;
    heights.reserve(words.size());
    for (const ReadingWord& word : words)
        if (word.bounds.height > 0) heights.push_back(word.bounds.height);
    if (heights.empty()) return layout;
    std::sort(heights.begin(), heights.end());
    const std::size_t heightCount = heights.size();
    layout.medianTextHeight = (heightCount % 2 == 1)
        ? heights[heightCount / 2]
        : (heights[heightCount / 2 - 1] + heights[heightCount / 2]) / 2.0;
    const double median = layout.medianTextHeight > 0 ? layout.medianTextHeight : 1.0;

    // 1. Group words into visual lines. Words in different panels/cells/controls or heading vs
    //    body never share a line. Words sorted by vertical center are clustered while their
    //    vertical overlap or center (baseline proxy) distance relative to the median matches.
    using CohortKey = std::tuple<Id, Id, Id, bool>;
    std::map<CohortKey, std::vector<std::size_t>> cohorts;
    for (std::size_t i = 0; i < words.size(); ++i) {
        const ReadingWord& word = words[i];
        cohorts[{word.panel, word.cell, word.control, word.heading}].push_back(i);
    }
    std::vector<OcrLine> rawLines;
    for (auto& entry : cohorts) {
        std::vector<std::size_t>& indices = entry.second;
        std::sort(indices.begin(), indices.end(), [&](std::size_t a, std::size_t b) {
            const double ca = reading_detail::centerY(words[a].bounds);
            const double cb = reading_detail::centerY(words[b].bounds);
            if (ca != cb) return ca < cb;
            if (words[a].bounds.x != words[b].bounds.x) return words[a].bounds.x < words[b].bounds.x;
            return a < b;
        });
        std::vector<OcrLine> groupLines;
        for (std::size_t index : indices) {
            const Box& box = words[index].bounds;
            bool placed = false;
            if (!groupLines.empty()) {
                OcrLine& last = groupLines.back();
                const Box& lineBox = last.bounds;
                const double minHeight = std::min(lineBox.height, box.height);
                const double overlap = std::max(0.0, std::min(lineBox.y + lineBox.height,
                                                               box.y + box.height) -
                                                       std::max(lineBox.y, box.y));
                const double ratio = minHeight > 0 ? overlap / minHeight : 0.0;
                const double centerDelta =
                    std::fabs(reading_detail::centerY(lineBox) - reading_detail::centerY(box));
                if (ratio >= options.lineOverlapRatio ||
                    centerDelta <= options.baselineTolerance * median) {
                    last.words.push_back(index);
                    last.bounds = unite(last.bounds, box);
                    placed = true;
                }
            }
            if (!placed) {
                OcrLine line;
                line.words.push_back(index);
                line.bounds = box;
                line.panel = words[index].panel;
                line.cell = words[index].cell;
                line.control = words[index].control;
                line.paragraph = words[index].paragraph;
                line.heading = words[index].heading;
                groupLines.push_back(std::move(line));
            }
        }
        for (OcrLine& line : groupLines) {
            reading_detail::finalizeLine(line, words);
            rawLines.push_back(std::move(line));
        }
    }

    // 2. Persistent gutter detection. Gaps between adjacent words inside a visual line become
    //    candidates; gaps from different lines are intersected so the gutter strip is free on
    //    every supporting line. A gutter needs at least `minGutterLines` supporting lines.
    double contentLeft = rawLines.front().bounds.x;
    double contentRight = rawLines.front().bounds.x + rawLines.front().bounds.width;
    for (const OcrLine& line : rawLines) {
        contentLeft = std::min(contentLeft, line.bounds.x);
        contentRight = std::max(contentRight, line.bounds.x + line.bounds.width);
    }
    const double contentWidth = std::max(1.0, contentRight - contentLeft);
    const double minGutterWidth = options.gutterWidthFactor * median;
    struct Gap {
        double left{}, right{};
        std::size_t line{};
    };
    std::vector<Gap> gaps;
    for (std::size_t li = 0; li < rawLines.size(); ++li) {
        const OcrLine& line = rawLines[li];
        if (line.heading) continue;
        for (std::size_t i = 1; i < line.words.size(); ++i) {
            const Box& previous = words[line.words[i - 1]].bounds;
            const Box& next = words[line.words[i]].bounds;
            const double left = previous.x + previous.width;
            const double gap = next.x - left;
            if (gap >= minGutterWidth) gaps.push_back({left, next.x, li});
        }
    }
    std::sort(gaps.begin(), gaps.end(), [](const Gap& a, const Gap& b) {
        if (a.left != b.left) return a.left < b.left;
        if (a.right != b.right) return a.right < b.right;
        return a.line < b.line;
    });
    struct GutterGroup {
        double left{}, right{};
        std::vector<std::size_t> lines;
    };
    std::vector<GutterGroup> groups;
    for (const Gap& gap : gaps) {
        if (!groups.empty()) {
            GutterGroup& current = groups.back();
            const double newLeft = std::max(current.left, gap.left);
            const double newRight = std::min(current.right, gap.right);
            if (newLeft < newRight - 1e-9) {
                current.left = newLeft;
                current.right = newRight;
                if (std::find(current.lines.begin(), current.lines.end(), gap.line) ==
                    current.lines.end())
                    current.lines.push_back(gap.line);
                continue;
            }
        }
        groups.push_back({gap.left, gap.right, {gap.line}});
    }
    struct ValidGutter {
        ReadingGutter gutter;
        std::vector<std::size_t> autoHeadings;
    };
    std::vector<ValidGutter> validGutters;
    const double eps = 1e-6;
    for (const GutterGroup& group : groups) {
        if (group.lines.size() < options.minGutterLines) continue;
        const double g0 = group.left;
        const double g1 = group.right;
        if (g1 - g0 <= 1e-9) continue;
        bool blocked = false;
        std::vector<std::size_t> autoHeadings;
        for (std::size_t li = 0; li < rawLines.size(); ++li) {
            const OcrLine& line = rawLines[li];
            if (line.heading) continue;
            bool crosses = false;
            for (std::size_t wi : line.words) {
                const Box& box = words[wi].bounds;
                if (box.x < g1 - eps && box.x + box.width > g0 + eps) {
                    crosses = true;
                    break;
                }
            }
            if (!crosses) continue;
            // A wide line that bridges the strip is a full-width heading, not a body line.
            if (line.bounds.width >= options.headingWidthRatio * contentWidth)
                autoHeadings.push_back(li);
            else {
                blocked = true;
                break;
            }
        }
        if (blocked) continue;
        validGutters.push_back({{g0, g1, group.lines.size()}, std::move(autoHeadings)});
    }
    std::sort(validGutters.begin(), validGutters.end(),
              [](const ValidGutter& a, const ValidGutter& b) {
                  if (a.gutter.supportingLines != b.gutter.supportingLines)
                      return a.gutter.supportingLines > b.gutter.supportingLines;
                  if ((a.gutter.right - a.gutter.left) != (b.gutter.right - b.gutter.left))
                      return (a.gutter.right - a.gutter.left) > (b.gutter.right - b.gutter.left);
                  return a.gutter.left < b.gutter.left;
              });
    std::vector<ValidGutter> chosen;
    for (const ValidGutter& candidate : validGutters) {
        bool overlaps = false;
        for (const ValidGutter& existing : chosen) {
            if (candidate.gutter.left < existing.gutter.right &&
                existing.gutter.left < candidate.gutter.right) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps) chosen.push_back(candidate);
    }
    std::sort(chosen.begin(), chosen.end(), [](const ValidGutter& a, const ValidGutter& b) {
        return a.gutter.left < b.gutter.left;
    });
    for (const ValidGutter& gutter : chosen) {
        layout.gutters.push_back(gutter.gutter);
        for (std::size_t li : gutter.autoHeadings) {
            rawLines[li].heading = true;
            rawLines[li].fullWidth = true;
        }
    }
    layout.columnCount = layout.gutters.empty() ? 1 : layout.gutters.size() + 1;

    // 3. Split lines into column segments; headings stay whole and tracked separately.
    std::vector<OcrLine> segments;
    for (OcrLine& line : rawLines) {
        if (line.heading) {
            bool spans = false;
            for (const ReadingGutter& gutter : layout.gutters) {
                const double gutterCenter = (gutter.left + gutter.right) / 2.0;
                if (line.bounds.x < gutterCenter &&
                    line.bounds.x + line.bounds.width > gutterCenter) {
                    spans = true;
                    break;
                }
            }
            line.fullWidth = line.bounds.width >= options.headingWidthRatio * contentWidth || spans;
            line.column = 0;
            segments.push_back(std::move(line));
            continue;
        }
        if (layout.gutters.empty()) {
            line.column = 0;
            segments.push_back(std::move(line));
            continue;
        }
        std::map<int, std::vector<std::size_t>> byColumn;
        for (std::size_t wi : line.words) {
            const Box& box = words[wi].bounds;
            const double centerX = box.x + box.width / 2.0;
            int column = 0;
            for (const ReadingGutter& gutter : layout.gutters)
                if (centerX > (gutter.left + gutter.right) / 2.0) ++column;
            byColumn[column].push_back(wi);
        }
        for (auto& entry : byColumn) {
            OcrLine segment;
            segment.words = entry.second;
            segment.panel = line.panel;
            segment.cell = line.cell;
            segment.control = line.control;
            segment.paragraph = line.paragraph;
            segment.heading = false;
            segment.fullWidth = false;
            segment.column = entry.first;
            segment.bounds = words[segment.words.front()].bounds;
            reading_detail::finalizeLine(segment, words);
            segments.push_back(std::move(segment));
        }
    }

    // 4. Reading order: headings partition the flow into vertical sections. Each section lists
    //    its heading first, then the body lines column by column, top to bottom.
    std::vector<std::size_t> headingIndices;
    std::vector<std::size_t> bodyIndices;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (segments[i].heading) headingIndices.push_back(i);
        else bodyIndices.push_back(i);
    }
    std::sort(headingIndices.begin(), headingIndices.end(), [&](std::size_t a, std::size_t b) {
        const double ya = reading_detail::centerY(segments[a].bounds);
        const double yb = reading_detail::centerY(segments[b].bounds);
        if (ya != yb) return ya < yb;
        if (segments[a].bounds.x != segments[b].bounds.x)
            return segments[a].bounds.x < segments[b].bounds.x;
        return a < b;
    });
    auto sectionOf = [&](std::size_t segmentIndex) {
        std::size_t section = 0;
        const double y = reading_detail::centerY(segments[segmentIndex].bounds);
        for (std::size_t heading : headingIndices)
            if (reading_detail::centerY(segments[heading].bounds) < y) ++section;
        return section;
    };
    for (std::size_t index : bodyIndices) segments[index].section = sectionOf(index);
    for (std::size_t index : headingIndices) segments[index].section = sectionOf(index);
    std::sort(bodyIndices.begin(), bodyIndices.end(), [&](std::size_t a, std::size_t b) {
        if (segments[a].section != segments[b].section)
            return segments[a].section < segments[b].section;
        if (segments[a].column != segments[b].column)
            return segments[a].column < segments[b].column;
        if (segments[a].bounds.y != segments[b].bounds.y)
            return segments[a].bounds.y < segments[b].bounds.y;
        if (segments[a].bounds.x != segments[b].bounds.x)
            return segments[a].bounds.x < segments[b].bounds.x;
        return a < b;
    });
    layout.lines.reserve(segments.size());
    std::size_t bodyCursor = 0;
    for (std::size_t section = 0; section <= headingIndices.size(); ++section) {
        if (section > 0) {
            layout.headings.push_back(layout.lines.size());
            layout.lines.push_back(segments[headingIndices[section - 1]]);
        }
        while (bodyCursor < bodyIndices.size() &&
               segments[bodyIndices[bodyCursor]].section == section) {
            layout.lines.push_back(segments[bodyIndices[bodyCursor]]);
            ++bodyCursor;
        }
    }
    while (bodyCursor < bodyIndices.size()) {
        layout.lines.push_back(segments[bodyIndices[bodyCursor]]);
        ++bodyCursor;
    }

    // 5. Links between adjacent lines in reading order.
    for (std::size_t i = 0; i + 1 < layout.lines.size(); ++i) {
        const OcrLine& a = layout.lines[i];
        const OcrLine& b = layout.lines[i + 1];
        LineLink link;
        link.before = i;
        link.after = i + 1;
        link.kind = LineJoinKind::Hard;
        const bool sameRegion = a.panel == b.panel && a.cell == b.cell && a.control == b.control;
        const bool headingBoundary = a.heading || b.heading || a.fullWidth || b.fullWidth;
        if (sameRegion && !headingBoundary && a.column == b.column && a.section == b.section) {
            bool paragraphOk = true;
            if (a.paragraph != 0 || b.paragraph != 0) {
                paragraphOk = a.paragraph == b.paragraph;
            } else {
                const double gap = b.bounds.y - (a.bounds.y + a.bounds.height);
                paragraphOk = gap <= options.paragraphGapFactor * median;
            }
            if (paragraphOk) {
                link.kind = reading_detail::endsWithHyphen(a) ? LineJoinKind::Hyphenated
                                                              : LineJoinKind::SoftWrap;
            }
        }
        layout.links.push_back(link);
    }
    return layout;
}

// ---------------------------------------------------------------------------------------------
// Phrase matching over a reading layout
// ---------------------------------------------------------------------------------------------

struct PhrasePiece {
    std::size_t line{};               // reading-order line index (into ReadingLayout::lines)
    std::vector<std::size_t> words;   // original input word indices covered on this line
    std::wstring text;                // matched portion in source spelling
    Box rect{};                       // rectangle for this line (separate rectangle per line)
    bool hyphenDropped{};             // joined spelling dropped this line's trailing hyphen
};

struct PhraseHit {
    std::size_t beginLine{}, endLine{};
    std::wstring literal;             // spelling with line-end hyphens kept and soft breaks as spaces
    std::wstring joined;              // spelling with end-of-line hyphens optionally removed
    bool joinedHyphen{};              // hit was found only through the joined spelling
    bool spansSoftBreak{};            // crossed at least one soft-wrapped line boundary
    std::vector<PhrasePiece> pieces;  // one piece (with its own rectangle) per contributing line
};

namespace reading_detail {

inline wchar_t foldAscii(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

inline std::wstring foldAsciiString(const std::wstring& input) {
    std::wstring out = input;
    for (wchar_t& c : out) c = foldAscii(c);
    return out;
}

struct FlowChar {
    std::size_t line{};
    std::size_t slot{};
    bool wordChar{};
};

struct Flow {
    std::wstring text;
    std::vector<FlowChar> map;
    std::vector<bool> droppedHyphen;  // indexed by reading-order line index
};

inline Flow buildFlow(const ReadingLayout& layout, const std::vector<ReadingWord>& words,
                      std::size_t beginLine, std::size_t endLine, bool dropHyphen) {
    Flow flow;
    flow.droppedHyphen.assign(layout.lines.size(), false);
    for (std::size_t li = beginLine; li <= endLine; ++li) {
        const OcrLine& line = layout.lines[li];
        for (std::size_t slot = 0; slot < line.words.size(); ++slot) {
            if (slot > 0) {
                flow.text += L' ';
                flow.map.push_back({li, slot, false});
            }
            const std::wstring& text = words[line.words[slot]].text;
            for (wchar_t c : text) {
                flow.text += c;
                flow.map.push_back({li, slot, true});
            }
        }
        if (li < endLine) {
            const LineLink& link = layout.links[li];
            if (link.kind == LineJoinKind::SoftWrap) {
                flow.text += L' ';
                flow.map.push_back({li, line.words.empty() ? 0 : line.words.size() - 1, false});
            } else if (link.kind == LineJoinKind::Hyphenated && dropHyphen) {
                if (!flow.text.empty() && flow.text.back() == L'-') {
                    flow.text.pop_back();
                    flow.map.pop_back();
                    flow.droppedHyphen[li] = true;
                }
            }
        }
    }
    return flow;
}

inline PhraseHit buildHit(const ReadingLayout& layout, const std::vector<ReadingWord>& words,
                          const Flow& flow, std::size_t runEnd, std::size_t pos, std::size_t end,
                          bool dropHyphen) {
    PhraseHit hit;
    hit.joinedHyphen = dropHyphen;
    hit.beginLine = layout.lines.size();
    hit.endLine = 0;
    // Per-line first/last word-character positions inside the match.
    struct Span { std::size_t line; std::size_t first, last; };
    std::vector<Span> spans;
    for (std::size_t k = pos; k < end; ++k) {
        const FlowChar& fc = flow.map[k];
        if (!fc.wordChar) continue;
        if (!spans.empty() && spans.back().line == fc.line) spans.back().last = k;
        else spans.push_back({fc.line, k, k});
    }
    for (const Span& span : spans) {
        PhrasePiece piece;
        piece.line = span.line;
        piece.text = flow.text.substr(span.first, span.last - span.first + 1);
        piece.hyphenDropped = dropHyphen && flow.droppedHyphen[span.line];
        const OcrLine& line = layout.lines[span.line];
        std::size_t firstSlot = flow.map[span.first].slot;
        std::size_t lastSlot = flow.map[span.last].slot;
        firstSlot = std::min(firstSlot, line.words.size() - 1);
        lastSlot = std::min(lastSlot, line.words.size() - 1);
        bool first = true;
        for (std::size_t slot = firstSlot; slot <= lastSlot; ++slot) {
            const std::size_t globalWord = line.words[slot];
            piece.words.push_back(globalWord);
            if (first) { piece.rect = words[globalWord].bounds; first = false; }
            else piece.rect = unite(piece.rect, words[globalWord].bounds);
        }
        if (hit.beginLine == layout.lines.size()) hit.beginLine = span.line;
        hit.endLine = span.line;
        hit.pieces.push_back(std::move(piece));
    }
    if (hit.pieces.empty()) {
        hit.beginLine = flow.map[pos].line;
        hit.endLine = flow.map[end - 1].line;
    }
    // Spellings: literal keeps end-of-line hyphens, joined drops them.
    if (!dropHyphen) {
        hit.literal = flow.text.substr(pos, end - pos);
        std::wstring joined;
        for (std::size_t k = pos; k < end; ++k) {
            bool drop = false;
            if (flow.text[k] == L'-' && flow.map[k].wordChar) {
                const std::size_t li = flow.map[k].line;
                if (li < runEnd && layout.links[li].kind == LineJoinKind::Hyphenated &&
                    (k + 1 >= flow.map.size() || flow.map[k + 1].line > li)) {
                    drop = true;
                }
            }
            if (!drop) joined += flow.text[k];
        }
        hit.joined = std::move(joined);
    } else {
        std::wstring literal;
        std::wstring joined;
        for (std::size_t k = pos; k < end; ++k) {
            if (k > pos && flow.map[k].line > flow.map[k - 1].line) {
                const std::size_t previousLine = flow.map[k - 1].line;
                if (previousLine < runEnd &&
                    layout.links[previousLine].kind == LineJoinKind::Hyphenated)
                    literal += L'-';
            }
            literal += flow.text[k];
            joined += flow.text[k];
        }
        hit.literal = std::move(literal);
        hit.joined = std::move(joined);
    }
    for (std::size_t li = hit.beginLine; li < hit.endLine && li < layout.links.size(); ++li)
        if (layout.links[li].kind == LineJoinKind::SoftWrap) hit.spansSoftBreak = true;
    return hit;
}

inline bool sameCoverage(const PhraseHit& a, const PhraseHit& b) {
    if (a.pieces.size() != b.pieces.size()) return false;
    for (std::size_t i = 0; i < a.pieces.size(); ++i) {
        if (a.pieces[i].line != b.pieces[i].line) return false;
        if (a.pieces[i].words != b.pieces[i].words) return false;
        if (a.pieces[i].text != b.pieces[i].text) return false;
    }
    return true;
}

}  // namespace reading_detail

// Finds occurrences of `query` in the layout's reading order. Phrases never cross a hard link
// (columns, cells, controls, panels, headings, paragraph breaks). A soft wrap contributes a
// single space and each contributing line yields its own rectangle. End-of-line hyphens keep
// the literal spelling; when `joinHyphens` is true the joined spelling (hyphen removed) is also
// tried with the original word mapping preserved. Matches found through the joined spelling
// have `joinedHyphen == true`. Case-insensitive for ASCII unless `caseSensitive` is set.
inline std::vector<PhraseHit> findPhrases(const ReadingLayout& layout,
                                          const std::vector<ReadingWord>& words,
                                          const std::wstring& query,
                                          bool joinHyphens = true,
                                          bool caseSensitive = false) {
    std::vector<PhraseHit> hits;
    const std::wstring needle = caseSensitive ? query : reading_detail::foldAsciiString(query);
    if (needle.empty() || layout.lines.empty() || layout.links.size() + 1 != layout.lines.size())
        return hits;
    std::size_t runStart = 0;
    while (runStart < layout.lines.size()) {
        std::size_t runEnd = runStart;
        while (runEnd + 1 < layout.lines.size() && layout.links[runEnd].joinable()) ++runEnd;
        for (int mode = 0; mode < 2; ++mode) {
            if (mode == 1) {
                if (!joinHyphens) break;
                bool hasHyphen = false;
                for (std::size_t li = runStart; li < runEnd; ++li)
                    if (layout.links[li].kind == LineJoinKind::Hyphenated) { hasHyphen = true; break; }
                if (!hasHyphen) break;
            }
            const bool dropHyphen = mode == 1;
            const reading_detail::Flow flow =
                reading_detail::buildFlow(layout, words, runStart, runEnd, dropHyphen);
            const std::wstring haystack =
                caseSensitive ? flow.text : reading_detail::foldAsciiString(flow.text);
            std::size_t pos = 0;
            while ((pos = haystack.find(needle, pos)) != std::wstring::npos) {
                const std::size_t end = pos + needle.size();
                PhraseHit hit = reading_detail::buildHit(layout, words, flow, runEnd, pos, end,
                                                         dropHyphen);
                bool duplicate = false;
                for (const PhraseHit& existing : hits)
                    if (reading_detail::sameCoverage(existing, hit)) { duplicate = true; break; }
                if (!duplicate) hits.push_back(std::move(hit));
                pos = end;
            }
        }
        runStart = runEnd + 1;
    }
    return hits;
}

}  // namespace vf
