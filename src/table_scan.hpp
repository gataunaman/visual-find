#pragma once
// Pure deterministic models for searching wide raster tables (PLANS.md feature 31).
// Visual offsets keep both axes, frozen columns/headers are separated before body matching,
// alternating horizontal strips are planned over per-segment coverage rectangles, and raster
// grid inference keeps cell identity independent of displayed text. No Win32 or OCR objects.
#include "search.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Two-axis visual offsets and drift detection
// ---------------------------------------------------------------------------------------------

// Signed document/scroll offset on both axes (positive = content scrolled right/down).
struct TableOffset {
    std::int64_t x{}, y{};
    bool operator==(const TableOffset&) const = default;
};

// Result of measuring one requested movement on both axes. A request on one axis must not
// produce motion on the other; any such motion is diagonal drift and is rejected.
struct MovementCheck {
    int requestedDx{}, requestedDy{};
    int observedDx{}, observedDy{};
    bool driftX{};         // unrequested x motion beyond tolerance, or opposite x sign
    bool driftY{};         // unrequested y motion beyond tolerance, or opposite y sign
    bool diagonalDrift{};  // drift on at least one axis
    bool missingX{};       // requested x motion did not happen at all
    bool missingY{};       // requested y motion did not happen at all
    bool accepted{};
};

inline MovementCheck measureMovement2D(int requestedDx, int requestedDy, int observedDx,
                                       int observedDy, int tolerance = 1) {
    MovementCheck check;
    check.requestedDx = requestedDx;
    check.requestedDy = requestedDy;
    check.observedDx = observedDx;
    check.observedDy = observedDy;
    const int tol = std::max(0, tolerance);
    auto opposite = [](int requested, int observed) {
        return requested != 0 && observed != 0 && ((requested > 0) != (observed > 0));
    };
    check.driftX = requestedDx == 0 ? std::abs(observedDx) > tol : opposite(requestedDx, observedDx);
    check.driftY = requestedDy == 0 ? std::abs(observedDy) > tol : opposite(requestedDy, observedDy);
    check.diagonalDrift = check.driftX || check.driftY;
    check.missingX = requestedDx != 0 && observedDx == 0;
    check.missingY = requestedDy != 0 && observedDy == 0;
    check.accepted = !check.diagonalDrift && !check.missingX && !check.missingY;
    return check;
}

// ---------------------------------------------------------------------------------------------
// Integer rectangles, frozen regions and body separation
// ---------------------------------------------------------------------------------------------

struct TableRect {
    int x{}, y{}, width{}, height{};
    int right() const { return x + width; }
    int bottom() const { return y + height; }
    bool empty() const { return width <= 0 || height <= 0; }
    bool operator==(const TableRect&) const = default;
};

inline std::int64_t tableRectArea(const TableRect& rect) {
    return rect.width > 0 && rect.height > 0
        ? static_cast<std::int64_t>(rect.width) * rect.height : 0;
}

inline std::optional<TableRect> intersectTableRect(const TableRect& a, const TableRect& b) {
    if (a.empty() || b.empty()) return std::nullopt;
    const int left = std::max(a.x, b.x);
    const int top = std::max(a.y, b.y);
    const int right = std::min(a.right(), b.right());
    const int bottom = std::min(a.bottom(), b.bottom());
    if (right <= left || bottom <= top) return std::nullopt;
    return TableRect{left, top, right - left, bottom - top};
}

inline TableRect uniteTableRect(const TableRect& a, const TableRect& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const int left = std::min(a.x, b.x);
    const int top = std::min(a.y, b.y);
    const int right = std::max(a.right(), b.right());
    const int bottom = std::max(a.bottom(), b.bottom());
    return TableRect{left, top, right - left, bottom - top};
}

inline bool tableRectContains(const TableRect& outer, const TableRect& inner) {
    if (outer.empty() || inner.empty()) return false;
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

// Widths/heights of frozen strips along the viewport edges. Cells wholly inside a strip are
// frozen (column A, header row); cells intersecting the body are clipped to it.
struct TableInsets {
    int frozenLeft{}, frozenTop{}, frozenRight{}, frozenBottom{};
    bool operator==(const TableInsets&) const = default;
};

inline TableRect tableBodyViewport(const TableRect& viewport, const TableInsets& insets) {
    if (viewport.empty()) return {};
    const int left = viewport.x + std::max(0, insets.frozenLeft);
    const int top = viewport.y + std::max(0, insets.frozenTop);
    const int right = viewport.right() - std::max(0, insets.frozenRight);
    const int bottom = viewport.bottom() - std::max(0, insets.frozenBottom);
    if (right <= left || bottom <= top) return TableRect{left, top, 0, 0};
    return TableRect{left, top, right - left, bottom - top};
}

enum class TableCoordSource { RasterInferred, Native, Mixed };

struct TableCell {
    Id id{};
    std::wstring text;
    TableRect frame{};
    std::optional<int> nativeRow, nativeCol;
    int row{-1}, col{-1};
    TableCoordSource source{TableCoordSource::RasterInferred};
    bool frozen{};
};

struct TableSplit {
    std::vector<TableCell> frozen;  // column A / header cells, never matched as body
    std::vector<TableCell> body;    // cells clipped to the usable body region
};

// Separates frozen columns/headers before any body cell matching. Body cells are clipped to
// the usable viewport so highlights never draw over frozen areas.
inline TableSplit splitTableCells(const std::vector<TableCell>& cells, const TableRect& viewport,
                                  const TableInsets& insets) {
    TableSplit split;
    const TableRect body = tableBodyViewport(viewport, insets);
    for (TableCell cell : cells) {
        if (cell.frame.empty()) continue;
        if (body.empty()) {
            cell.frozen = true;
            split.frozen.push_back(std::move(cell));
            continue;
        }
        const auto clipped = intersectTableRect(cell.frame, body);
        if (!clipped) {
            cell.frozen = true;
            split.frozen.push_back(std::move(cell));
            continue;
        }
        cell.frame = *clipped;
        cell.frozen = false;
        split.body.push_back(std::move(cell));
    }
    return split;
}

// ---------------------------------------------------------------------------------------------
// Grid inference and cell identity
// ---------------------------------------------------------------------------------------------

struct TableGrid {
    std::vector<TableCell> cells;
    std::vector<double> rowBaselines;       // shared baseline/centre y per absolute row index
    std::vector<double> columnSeparators;   // inferred x separators between adjacent raster columns
    int rows{}, cols{};
};

// Deterministic identity from grid coordinates, independent of the cell's displayed text so
// adjacent cells with the same value retain distinct identities.
inline Id tableCellKey(int row, int col) {
    const std::uint64_t r = static_cast<std::uint64_t>(std::max(row, 0)) + 1;
    const std::uint64_t c = static_cast<std::uint64_t>(std::max(col, 0)) + 1;
    return (r << 32) ^ (c * 0x9E3779B97F4A7C15ull + 0x517CC1B727220A95ull);
}

// Builds row/column coordinates for observed cells. Native row/column coordinates are
// preferred wherever exposed; raster cells get coordinates inferred from shared row baselines
// (vertical centre bands) and column bands (horizontal interval overlap). Adjacent column
// bands produce explicit separators. Cell ids are then assigned from (row, col), never text.
inline TableGrid buildTableGrid(const std::vector<TableCell>& input) {
    TableGrid grid;
    std::vector<TableCell> cells;
    for (const TableCell& cell : input)
        if (!cell.frame.empty()) cells.push_back(cell);
    if (cells.empty()) return grid;

    std::vector<double> heights;
    heights.reserve(cells.size());
    for (const auto& cell : cells) heights.push_back(double(cell.frame.height));
    std::sort(heights.begin(), heights.end());
    const double medianHeight = heights[heights.size() / 2];
    const double rowTolerance = std::max(2.0, medianHeight * 0.5);

    // Vertical baseline bands: sorted centres join the previous band when within tolerance.
    std::vector<std::size_t> order(cells.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const double ca = cells[a].frame.y + cells[a].frame.height * 0.5;
        const double cb = cells[b].frame.y + cells[b].frame.height * 0.5;
        if (ca != cb) return ca < cb;
        if (cells[a].frame.x != cells[b].frame.x) return cells[a].frame.x < cells[b].frame.x;
        return a < b;
    });
    struct RowBand { double sumCentre{}; int count{}; double centre{}; };
    std::vector<RowBand> rowBands;
    std::vector<int> geometricRow(cells.size(), 0);
    for (std::size_t index : order) {
        const double centre = cells[index].frame.y + cells[index].frame.height * 0.5;
        if (!rowBands.empty() && std::abs(centre - rowBands.back().centre) <= rowTolerance) {
            RowBand& band = rowBands.back();
            band.sumCentre += centre;
            ++band.count;
            band.centre = band.sumCentre / band.count;
            geometricRow[index] = static_cast<int>(rowBands.size()) - 1;
        } else {
            RowBand band;
            band.sumCentre = centre;
            band.count = 1;
            band.centre = centre;
            rowBands.push_back(band);
            geometricRow[index] = static_cast<int>(rowBands.size()) - 1;
        }
    }

    // Horizontal column bands: sorted by left edge, merging overlapping x intervals.
    std::vector<std::size_t> byX(cells.size());
    for (std::size_t i = 0; i < byX.size(); ++i) byX[i] = i;
    std::sort(byX.begin(), byX.end(), [&](std::size_t a, std::size_t b) {
        if (cells[a].frame.x != cells[b].frame.x) return cells[a].frame.x < cells[b].frame.x;
        if (cells[a].frame.y != cells[b].frame.y) return cells[a].frame.y < cells[b].frame.y;
        return a < b;
    });
    struct ColumnBand { int left{}; int right{}; };
    std::vector<ColumnBand> columnBands;
    std::vector<int> geometricCol(cells.size(), 0);
    for (std::size_t index : byX) {
        const int left = cells[index].frame.x;
        const int right = cells[index].frame.right();
        int found = -1;
        int bestOverlap = 0;
        for (std::size_t band = 0; band < columnBands.size(); ++band) {
            const int overlapLeft = std::max(left, columnBands[band].left);
            const int overlapRight = std::min(right, columnBands[band].right);
            const int overlap = overlapRight - overlapLeft;
            if (overlap > bestOverlap) {
                bestOverlap = overlap;
                found = static_cast<int>(band);
            }
        }
        if (found >= 0) {
            columnBands[found].left = std::min(columnBands[found].left, left);
            columnBands[found].right = std::max(columnBands[found].right, right);
            geometricCol[index] = found;
        } else {
            columnBands.push_back(ColumnBand{left, right});
            geometricCol[index] = static_cast<int>(columnBands.size()) - 1;
        }
    }
    std::vector<std::size_t> bandOrder(columnBands.size());
    for (std::size_t i = 0; i < bandOrder.size(); ++i) bandOrder[i] = i;
    std::sort(bandOrder.begin(), bandOrder.end(), [&](std::size_t a, std::size_t b) {
        if (columnBands[a].left != columnBands[b].left)
            return columnBands[a].left < columnBands[b].left;
        return a < b;
    });
    std::vector<int> remap(columnBands.size(), 0);
    for (std::size_t newIndex = 0; newIndex < bandOrder.size(); ++newIndex)
        remap[bandOrder[newIndex]] = static_cast<int>(newIndex);
    std::vector<ColumnBand> sortedBands(columnBands.size());
    for (std::size_t newIndex = 0; newIndex < bandOrder.size(); ++newIndex)
        sortedBands[newIndex] = columnBands[bandOrder[newIndex]];
    for (std::size_t i = 0; i < cells.size(); ++i)
        geometricCol[i] = remap[geometricCol[i]];

    int maxRow = -1, maxCol = -1;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        TableCell& cell = cells[i];
        cell.row = cell.nativeRow ? *cell.nativeRow : geometricRow[i];
        cell.col = cell.nativeCol ? *cell.nativeCol : geometricCol[i];
        if (cell.nativeRow && cell.nativeCol) cell.source = TableCoordSource::Native;
        else if (cell.nativeRow || cell.nativeCol) cell.source = TableCoordSource::Mixed;
        else cell.source = TableCoordSource::RasterInferred;
        maxRow = std::max(maxRow, cell.row);
        maxCol = std::max(maxCol, cell.col);
    }
    grid.rows = maxRow + 1;
    grid.cols = maxCol + 1;
    grid.rowBaselines.assign(static_cast<std::size_t>(std::max(grid.rows, 0)), 0.0);
    std::vector<int> baselineCounts(static_cast<std::size_t>(std::max(grid.rows, 0)), 0);
    for (const TableCell& cell : cells) {
        if (cell.row < 0 || cell.row >= grid.rows) continue;
        const double centre = cell.frame.y + cell.frame.height * 0.5;
        grid.rowBaselines[static_cast<std::size_t>(cell.row)] += centre;
        ++baselineCounts[static_cast<std::size_t>(cell.row)];
    }
    for (int row = 0; row < grid.rows; ++row) {
        const int count = baselineCounts[static_cast<std::size_t>(row)];
        if (count > 0)
            grid.rowBaselines[static_cast<std::size_t>(row)] /= count;
    }
    for (std::size_t i = 1; i < sortedBands.size(); ++i) {
        const double left = double(sortedBands[i].left);
        const double right = double(sortedBands[i - 1].right);
        grid.columnSeparators.push_back((left + right) * 0.5);
    }
    for (TableCell& cell : cells) cell.id = tableCellKey(cell.row, cell.col);
    grid.cells = std::move(cells);
    return grid;
}

// Case-folded cell text search; each matching cell (even with identical text) is returned
// separately with its own coordinates and id.
inline std::vector<const TableCell*> findTableCells(const TableGrid& grid,
                                                    const std::wstring& query) {
    const std::wstring needle = normalize(query);
    std::vector<const TableCell*> result;
    if (needle.empty()) return result;
    for (const TableCell& cell : grid.cells) {
        if (normalize(cell.text).find(needle) != std::wstring::npos) result.push_back(&cell);
    }
    return result;
}

// Document <-> current viewport frame relocation on both axes.
inline TableRect tableFrameForDocument(const TableRect& document, const TableOffset& offset) {
    return TableRect{document.x - static_cast<int>(offset.x),
                     document.y - static_cast<int>(offset.y), document.width, document.height};
}

inline TableRect tableDocumentForFrame(const TableRect& frame, const TableOffset& offset) {
    return TableRect{frame.x + static_cast<int>(offset.x),
                     frame.y + static_cast<int>(offset.y), frame.width, frame.height};
}

// ---------------------------------------------------------------------------------------------
// Covered rectangles per segment and corner flags
// ---------------------------------------------------------------------------------------------

struct TableCornerFlags {
    bool topLeft{}, topRight{}, bottomLeft{}, bottomRight{};
    bool complete() const { return topLeft && topRight && bottomLeft && bottomRight; }
    int missingCount() const {
        return (topLeft ? 0 : 1) + (topRight ? 0 : 1) + (bottomLeft ? 0 : 1) +
               (bottomRight ? 0 : 1);
    }
    std::vector<int> missing() const {
        std::vector<int> result;
        if (!topLeft) result.push_back(0);
        if (!topRight) result.push_back(1);
        if (!bottomLeft) result.push_back(2);
        if (!bottomRight) result.push_back(3);
        return result;
    }
};

// Exact area of `rects` union clipped to `region` (non-overlapping coverage is not assumed).
inline std::int64_t tableCoveredArea(const std::vector<TableRect>& rects,
                                     const TableRect& region) {
    if (region.empty()) return 0;
    std::vector<TableRect> clipped;
    std::vector<int> xs, ys;
    for (const TableRect& rect : rects) {
        const auto part = intersectTableRect(rect, region);
        if (!part) continue;
        clipped.push_back(*part);
        xs.push_back(part->x);
        xs.push_back(part->right());
        ys.push_back(part->y);
        ys.push_back(part->bottom());
    }
    if (clipped.empty()) return 0;
    std::sort(xs.begin(), xs.end());
    xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    std::int64_t area = 0;
    for (std::size_t xi = 0; xi + 1 < xs.size(); ++xi) {
        const int left = xs[xi];
        const int right = xs[xi + 1];
        if (right <= left) continue;
        for (std::size_t yi = 0; yi + 1 < ys.size(); ++yi) {
            const int top = ys[yi];
            const int bottom = ys[yi + 1];
            if (bottom <= top) continue;
            const int midX = left;
            const int midY = top;
            bool covered = false;
            for (const TableRect& rect : clipped) {
                if (midX >= rect.x && midX < rect.right() && midY >= rect.y &&
                    midY < rect.bottom()) {
                    covered = true;
                    break;
                }
            }
            if (covered)
                area += static_cast<std::int64_t>(right - left) * (bottom - top);
        }
    }
    return area;
}

inline bool tableRegionCovered(const std::vector<TableRect>& rects, const TableRect& region) {
    if (region.empty()) return false;
    return tableCoveredArea(rects, region) == tableRectArea(region);
}

inline std::array<TableRect, 4> tableCornerRegions(const TableRect& content, int cornerSize) {
    std::array<TableRect, 4> corners{};
    if (content.empty() || cornerSize <= 0) return corners;
    const int width = std::min(cornerSize, content.width);
    const int height = std::min(cornerSize, content.height);
    corners[0] = TableRect{content.x, content.y, width, height};                       // TL
    corners[1] = TableRect{content.right() - width, content.y, width, height};         // TR
    corners[2] = TableRect{content.x, content.bottom() - height, width, height};       // BL
    corners[3] = TableRect{content.right() - width, content.bottom() - height, width, height};
    return corners;
}

// Per-segment covered rectangles. Missing corner flags are computed from exact union coverage,
// so partial edges cannot pretend a corner was scanned.
class TableCoverage {
    struct Segment {
        Id id{};
        TableRect content{};
        std::vector<TableRect> covered;
    };
    std::vector<Segment> segments_;

    Segment* find(Id segment) {
        for (auto& entry : segments_) if (entry.id == segment) return &entry;
        return nullptr;
    }
    const Segment* find(Id segment) const {
        for (const auto& entry : segments_) if (entry.id == segment) return &entry;
        return nullptr;
    }
public:
    void beginSegment(Id segment, const TableRect& content) {
        if (Segment* existing = find(segment)) {
            existing->content = content;
            existing->covered.clear();
            return;
        }
        segments_.push_back(Segment{segment, content, {}});
    }
    void addCovered(Id segment, const TableRect& rect) {
        if (rect.empty()) return;
        if (Segment* existing = find(segment)) existing->covered.push_back(rect);
    }
    bool hasSegment(Id segment) const { return find(segment) != nullptr; }
    const std::vector<TableRect>& coveredRects(Id segment) const {
        static const std::vector<TableRect> empty;
        const Segment* existing = find(segment);
        return existing ? existing->covered : empty;
    }
    TableRect contentRect(Id segment) const {
        const Segment* existing = find(segment);
        return existing ? existing->content : TableRect{};
    }
    std::int64_t coveredArea(Id segment) const {
        const Segment* existing = find(segment);
        return existing ? tableCoveredArea(existing->covered, existing->content) : 0;
    }
    TableCornerFlags missingCorners(Id segment, int cornerSize) const {
        TableCornerFlags flags;
        const Segment* existing = find(segment);
        if (!existing) return flags;
        const auto corners = tableCornerRegions(existing->content, cornerSize);
        flags.topLeft = tableRegionCovered(existing->covered, corners[0]);
        flags.topRight = tableRegionCovered(existing->covered, corners[1]);
        flags.bottomLeft = tableRegionCovered(existing->covered, corners[2]);
        flags.bottomRight = tableRegionCovered(existing->covered, corners[3]);
        return flags;
    }
};

// ---------------------------------------------------------------------------------------------
// Alternating horizontal strip traversal
// ---------------------------------------------------------------------------------------------

struct StripMove {
    int strip{};           // strip being traversed (source strip for a vertical step)
    int dx{}, dy{};        // signed requested movement on both axes
    bool startsStrip{};
    bool endsStrip{};
    bool verticalStep{};   // advance to the next strip; direction reverses there
    bool operator==(const StripMove&) const = default;
};

// Plans one bounded movement at a time. Each strip is traversed fully in one horizontal
// direction; alternate strips reverse direction so returning across the table is avoided.
// Horizontal distance is content width minus viewport width; one vertical step advances a strip.
class StripTraversal {
    int stripCount_{};
    int horizontalDistance_{};
    int horizontalStep_{};
    int verticalStep_{};
    int visitsPerStrip_{1};
    int strip_{};
    int visit_{};
    int direction_{1};
    bool verticalPending_{};
public:
    StripTraversal() = default;
    StripTraversal(int stripCount, int horizontalDistance, int horizontalStep, int verticalStep) {
        if (stripCount <= 0 || horizontalStep <= 0 || verticalStep <= 0) return;
        stripCount_ = stripCount;
        horizontalDistance_ = std::max(0, horizontalDistance);
        horizontalStep_ = horizontalStep;
        verticalStep_ = verticalStep;
        visitsPerStrip_ = horizontalDistance_ <= 0
            ? 1 : (horizontalDistance_ + horizontalStep_ - 1) / horizontalStep_;
        direction_ = 1;
        strip_ = 0;
    }
    bool done() const { return strip_ >= stripCount_; }
    int currentStrip() const { return strip_; }
    int direction() const { return direction_; }
    int visitsPerStrip() const { return visitsPerStrip_; }
    int stripCount() const { return stripCount_; }

    std::optional<StripMove> next() {
        if (done()) return std::nullopt;
        if (verticalPending_) {
            verticalPending_ = false;
            StripMove move;
            move.strip = strip_;
            move.dy = verticalStep_;
            move.verticalStep = true;
            move.endsStrip = true;
            ++strip_;
            if (strip_ < stripCount_) {
                visit_ = 0;
                direction_ = (strip_ % 2 == 0) ? 1 : -1;
            }
            return move;
        }
        StripMove move;
        move.strip = strip_;
        const int travelled = visit_ * horizontalStep_;
        const int remaining = horizontalDistance_ - travelled;
        const int magnitude = std::max(0, std::min(horizontalStep_, remaining));
        move.dx = direction_ * magnitude;
        move.startsStrip = visit_ == 0;
        ++visit_;
        if (visit_ >= visitsPerStrip_) {
            move.endsStrip = true;
            if (strip_ + 1 < stripCount_)
                verticalPending_ = true;
            else
                ++strip_;
        }
        return move;
    }
};

}  // namespace vf
