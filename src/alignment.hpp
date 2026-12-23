#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace vf {

// Tightly packed 32-bit BGRA frame (bytes 0,1,2,3 = blue, green, red, alpha). This module is
// pure pixel math: it never touches windows, OCR or provider state.
struct FrameBuffer {
    const unsigned char* pixels{};
    int width{};
    int height{};
    int stride{};  // bytes per row; 0 means width * 4
};

struct PanelArea {
    int x{}, y{}, width{}, height{};
};

// Fixed chrome around a moving document interior.
struct PanelInsets {
    int left{}, top{}, right{}, bottom{};
};

// Optional prior vertical offset (scroll telemetry). When `priorAvailable`, candidate dy values
// are restricted to `priorDy +/- priorUncertainty` (uncertainty 0 means exactly priorDy).
struct AlignmentOptions {
    int downsample{4};              // coarse-pass block size in pixels
    int maxHorizontalShift{};       // optional |dx| search range; 0 searches dx = 0 only
    int bandHeight{16};             // horizontal band height in pixels
    int minSupportingBands{2};      // separated informative bands that must agree
    int minSupportingPixels{128};   // matched feature pixels required (original pixels)
    int minBandSeparation{16};      // span between first and last supporting band centers
    double edgeThreshold{16.0};     // luma step that marks a feature pixel
    double pixelTolerance{12.0};    // luma difference that counts as a matching feature pixel
    double bandTolerance{12.0};     // band error that counts as supporting
    double maxMedianError{18.0};    // largest acceptable robust (median) error
    double minErrorMargin{4.0};     // advantage over best competing shift
    double tieTolerance{2.0};       // errors within this are tied
    int maxSeeds{8};                // coarse peaks refined at full resolution
    bool priorAvailable{};
    int priorDy{};
    int priorUncertainty{};
};

enum class AlignmentStatus {
    Confident,
    Ambiguous,
    InsufficientEvidence,
    NoOverlap,
    InsufficientOverlap,
    InvalidInput,
};

struct ShiftCandidate {
    int dx{};
    int dy{};
    double error{};
    int supportingBands{};
    int supportingPixels{};
    int informativeBands{};
    int overlapWidth{};
    int overlapHeight{};
    double supportSpan{};
};

// dy is the increase in document offset: offset_new = offset_old + dy. For a downward scroll the
// content moves up, so old pixel (x + dx, y + dy) is compared with new pixel (x, y).
struct AlignmentResult {
    bool confident{};
    bool ambiguous{};
    AlignmentStatus status{AlignmentStatus::InsufficientEvidence};
    int dx{};
    int dy{};
    double error{};
    double margin{};
    int supportingBands{};
    int supportingPixels{};
    int informativeBands{};
    int overlapWidth{};
    int overlapHeight{};
    std::vector<ShiftCandidate> candidates;
};

// --- position mapping helpers (PLANS.md section 11 formulas) ---
inline int advanceOffset(int previousOffset, int d) { return previousOffset + d; }
inline int documentY(int offsetNew, int yInMovingPane) { return offsetNew + yInMovingPane; }
inline int desktopY(int paneTop, int fixedHeader, int documentYValue, int offsetCurrent) {
    return paneTop + fixedHeader + documentYValue - offsetCurrent;
}
inline int overlapWidth(int width, int dx) { return std::max(0, width - std::abs(dx)); }
inline int overlapHeight(int height, int dy) { return std::max(0, height - std::abs(dy)); }

namespace alignment_detail {

inline unsigned char lumaAt(const unsigned char* pixel) {
    return static_cast<unsigned char>((unsigned(pixel[2]) * 77u + unsigned(pixel[1]) * 150u +
                                       unsigned(pixel[0]) * 29u) >> 8);
}

struct Grid {
    int width{}, height{}, step{1};
    std::vector<unsigned char> luma;
    std::vector<unsigned char> edge;
};

inline bool extractMovingArea(const FrameBuffer& frame, const PanelArea& area, Grid& out) {
    if (!frame.pixels || frame.width <= 0 || frame.height <= 0) return false;
    const int stride = frame.stride > 0 ? frame.stride : frame.width * 4;
    if (stride < frame.width * 4) return false;
    if (area.width <= 0 || area.height <= 0 || area.x < 0 || area.y < 0 ||
        area.x + area.width > frame.width || area.y + area.height > frame.height)
        return false;
    out.width = area.width;
    out.height = area.height;
    out.step = 1;
    out.luma.resize(static_cast<std::size_t>(area.width) * static_cast<std::size_t>(area.height));
    for (int y = 0; y < area.height; ++y) {
        const unsigned char* row = frame.pixels + static_cast<std::size_t>(area.y + y) * stride +
                                   static_cast<std::size_t>(area.x) * 4;
        for (int x = 0; x < area.width; ++x)
            out.luma[static_cast<std::size_t>(y) * area.width + x] = lumaAt(row + x * 4);
    }
    return true;
}

inline void buildEdges(Grid& grid, double threshold) {
    const int w = grid.width, h = grid.height;
    grid.edge.assign(static_cast<std::size_t>(w) * h, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * w + x;
            const int value = grid.luma[index];
            int strongest = 0;
            if (x > 0) strongest = std::max(strongest, std::abs(value - int(grid.luma[index - 1])));
            if (x + 1 < w) strongest = std::max(strongest, std::abs(value - int(grid.luma[index + 1])));
            if (y > 0) strongest = std::max(strongest, std::abs(value - int(grid.luma[index - w])));
            if (y + 1 < h) strongest = std::max(strongest, std::abs(value - int(grid.luma[index + w])));
            if (double(strongest) > threshold) grid.edge[index] = 1;
        }
    }
}

inline Grid downsample(const Grid& full, int scale, double edgeThreshold) {
    Grid coarse;
    coarse.step = scale;
    coarse.width = std::max(1, full.width / scale);
    coarse.height = std::max(1, full.height / scale);
    coarse.luma.resize(static_cast<std::size_t>(coarse.width) * coarse.height);
    for (int cy = 0; cy < coarse.height; ++cy) {
        const int y0 = cy * scale;
        const int y1 = std::min(full.height, y0 + scale);
        for (int cx = 0; cx < coarse.width; ++cx) {
            const int x0 = cx * scale;
            const int x1 = std::min(full.width, x0 + scale);
            long long sum = 0;
            int count = 0;
            for (int y = y0; y < y1; ++y) {
                const std::size_t row = static_cast<std::size_t>(y) * full.width;
                for (int x = x0; x < x1; ++x) {
                    sum += full.luma[row + x];
                    ++count;
                }
            }
            coarse.luma[static_cast<std::size_t>(cy) * coarse.width + cx] =
                static_cast<unsigned char>(count > 0 ? sum / count : 0);
        }
    }
    buildEdges(coarse, edgeThreshold);
    return coarse;
}

struct Metrics {
    bool valid{};
    double error{std::numeric_limits<double>::infinity()};
    int supportingBands{};
    int informativeBands{};
    int supportingPixels{};
    double supportSpan{};
    int overlapWidth{};
    int overlapHeight{};
};

inline Metrics evaluateShift(const Grid& oldGrid, const Grid& newGrid, int sx, int sy,
                             const AlignmentOptions& options) {
    Metrics result;
    if (oldGrid.width != newGrid.width || oldGrid.height != newGrid.height ||
        oldGrid.step != newGrid.step)
        return result;
    const int w = oldGrid.width, h = oldGrid.height;
    const int x0 = std::max(0, -sx);
    const int x1 = std::min(w, w - sx);
    const int y0 = std::max(0, -sy);
    const int y1 = std::min(h, h - sy);
    if (x1 <= x0 || y1 <= y0) return result;

    result.valid = true;
    result.overlapWidth = (x1 - x0) * oldGrid.step;
    result.overlapHeight = (y1 - y0) * oldGrid.step;

    const int bandRows = std::max(1, (options.bandHeight + oldGrid.step / 2) / oldGrid.step);
    const long long pixelScale = static_cast<long long>(oldGrid.step) * oldGrid.step;
    constexpr long long minBandActiveOriginal = 16;
    std::vector<double> bandErrors;
    double firstCenter = 0.0, lastCenter = 0.0;
    bool haveCenter = false;

    for (int by = y0; by < y1; by += bandRows) {
        const int byEnd = std::min(by + bandRows, y1);
        long long active = 0;
        long long matched = 0;
        long long diffSum = 0;
        for (int yy = by; yy < byEnd; ++yy) {
            const int oy = yy + sy;
            const std::size_t newRow = static_cast<std::size_t>(yy) * w;
            const std::size_t oldRow = static_cast<std::size_t>(oy) * w;
            for (int xx = x0; xx < x1; ++xx) {
                const int ox = xx + sx;
                if (!oldGrid.edge[oldRow + ox] && !newGrid.edge[newRow + xx]) continue;
                ++active;
                const int diff = std::abs(int(oldGrid.luma[oldRow + ox]) - int(newGrid.luma[newRow + xx]));
                diffSum += diff;
                if (double(diff) <= options.pixelTolerance) ++matched;
            }
        }
        if (active == 0 || active * pixelScale < minBandActiveOriginal) continue;
        ++result.informativeBands;
        const double bandError = double(diffSum) / double(active);
        bandErrors.push_back(bandError);
        if (bandError <= options.bandTolerance) {
            ++result.supportingBands;
            result.supportingPixels += static_cast<int>(matched * pixelScale);
            const double center = (double(by) + double(byEnd)) * 0.5 * oldGrid.step;
            if (!haveCenter) { firstCenter = lastCenter = center; haveCenter = true; }
            else { firstCenter = std::min(firstCenter, center); lastCenter = std::max(lastCenter, center); }
        }
    }

    if (bandErrors.empty()) return result;
    std::sort(bandErrors.begin(), bandErrors.end());
    const std::size_t count = bandErrors.size();
    result.error = (count % 2 == 1) ? bandErrors[count / 2]
                                    : (bandErrors[count / 2 - 1] + bandErrors[count / 2]) * 0.5;
    result.supportSpan = result.supportingBands >= 2 ? lastCenter - firstCenter : 0.0;
    return result;
}

inline bool eligible(const ShiftCandidate& candidate, const AlignmentOptions& options) {
    return candidate.error <= options.maxMedianError &&
           candidate.supportingBands >= options.minSupportingBands &&
           candidate.supportingPixels >= options.minSupportingPixels &&
           candidate.supportSpan >= double(options.minBandSeparation);
}

inline bool eligible(const Metrics& metrics, const AlignmentOptions& options) {
    return metrics.valid && eligible(ShiftCandidate{0, 0, metrics.error, metrics.supportingBands,
                                                    metrics.supportingPixels, metrics.informativeBands,
                                                    metrics.overlapWidth, metrics.overlapHeight,
                                                    metrics.supportSpan},
                                     options);
}

inline bool betterCandidate(const ShiftCandidate& a, const ShiftCandidate& b) {
    if (a.error != b.error) return a.error < b.error;
    if (a.supportingBands != b.supportingBands) return a.supportingBands > b.supportingBands;
    if (a.supportingPixels != b.supportingPixels) return a.supportingPixels > b.supportingPixels;
    const int ady = std::abs(a.dy), bdy = std::abs(b.dy);
    if (ady != bdy) return ady < bdy;  // never prefer the larger shift on a tie
    if (a.dy != b.dy) return a.dy < b.dy;
    const int adx = std::abs(a.dx), bdx = std::abs(b.dx);
    if (adx != bdx) return adx < bdx;
    return a.dx < b.dx;
}

inline ShiftCandidate makeCandidate(int dx, int dy, const Metrics& metrics) {
    ShiftCandidate candidate;
    candidate.dx = dx;
    candidate.dy = dy;
    candidate.error = metrics.error;
    candidate.supportingBands = metrics.supportingBands;
    candidate.supportingPixels = metrics.supportingPixels;
    candidate.informativeBands = metrics.informativeBands;
    candidate.overlapWidth = metrics.overlapWidth;
    candidate.overlapHeight = metrics.overlapHeight;
    candidate.supportSpan = metrics.supportSpan;
    return candidate;
}

inline int distance(const ShiftCandidate& a, const ShiftCandidate& b) {
    return std::max(std::abs(a.dx - b.dx), std::abs(a.dy - b.dy));
}

inline bool evaluateInputs(const FrameBuffer& oldFrame, const FrameBuffer& newFrame,
                           const PanelArea& area, const AlignmentOptions& options,
                           Grid& oldGrid, Grid& newGrid, AlignmentResult& result) {
    result = AlignmentResult{};
    if (!extractMovingArea(oldFrame, area, oldGrid) || !extractMovingArea(newFrame, area, newGrid)) {
        result.status = AlignmentStatus::InvalidInput;
        return false;
    }
    if (area.width < 2 || area.height < 2) {
        result.status = AlignmentStatus::InsufficientOverlap;
        return false;
    }
    buildEdges(oldGrid, options.edgeThreshold);
    buildEdges(newGrid, options.edgeThreshold);
    return true;
}

inline AlignmentResult alignImpl(const FrameBuffer& oldFrame, const FrameBuffer& newFrame,
                                 const PanelArea& area, const AlignmentOptions& options) {
    AlignmentResult result;
    Grid oldFull, newFull;
    if (!evaluateInputs(oldFrame, newFrame, area, options, oldFull, newFull, result)) return result;

    const int width = area.width, height = area.height;
    const int dyLimit = height - 1;
    int dyMin = -dyLimit, dyMax = dyLimit;
    if (options.priorAvailable) {
        const int uncertainty = std::max(0, options.priorUncertainty);
        dyMin = std::max(dyMin, options.priorDy - uncertainty);
        dyMax = std::min(dyMax, options.priorDy + uncertainty);
    }
    int dxLimit = std::min(std::max(0, options.maxHorizontalShift), width - 1);
    if (dyMin > dyMax) {
        result.status = AlignmentStatus::InsufficientOverlap;
        return result;
    }

    const int scale = std::clamp(options.downsample, 1, std::max(1, std::min(width, height)));
    // Averaging blocks can move the coarse minimum by more than one block; refine a wider
    // neighborhood around each coarse peak at full resolution.
    const int refineRadius = std::max(1, 2 * scale);
    Grid oldCoarse = downsample(oldFull, scale, options.edgeThreshold);
    Grid newCoarse = downsample(newFull, scale, options.edgeThreshold);

    struct CoarseCandidate {
        int dx{}, dy{};
        Metrics metrics;
    };
    std::vector<CoarseCandidate> coarseCandidates;
    const int maxCoarseDx = dxLimit > 0 ? (dxLimit + scale - 1) / scale : 0;
    for (int sy = -(oldCoarse.height - 1); sy <= oldCoarse.height - 1; ++sy) {
        const int dy = sy * scale;
        if (dy + refineRadius < dyMin || dy - refineRadius > dyMax) continue;
        for (int sx = -maxCoarseDx; sx <= maxCoarseDx; ++sx) {
            const int dx = sx * scale;
            if (dx + refineRadius < -dxLimit || dx - refineRadius > dxLimit) continue;
            const Metrics metrics = evaluateShift(oldCoarse, newCoarse, sx, sy, options);
            if (!metrics.valid || metrics.informativeBands == 0) continue;
            coarseCandidates.push_back({dx, dy, metrics});
        }
    }
    if (coarseCandidates.empty()) {
        result.status = AlignmentStatus::InsufficientEvidence;
        return result;
    }

    std::sort(coarseCandidates.begin(), coarseCandidates.end(),
              [](const CoarseCandidate& a, const CoarseCandidate& b) {
                  if (a.metrics.error != b.metrics.error) return a.metrics.error < b.metrics.error;
                  if (a.metrics.supportingBands != b.metrics.supportingBands)
                      return a.metrics.supportingBands > b.metrics.supportingBands;
                  if (a.metrics.supportingPixels != b.metrics.supportingPixels)
                      return a.metrics.supportingPixels > b.metrics.supportingPixels;
                  const int ady = std::abs(a.dy), bdy = std::abs(b.dy);
                  if (ady != bdy) return ady < bdy;
                  if (a.dy != b.dy) return a.dy < b.dy;
                  const int adx = std::abs(a.dx), bdx = std::abs(b.dx);
                  if (adx != bdx) return adx < bdx;
                  return a.dx < b.dx;
              });

    std::vector<CoarseCandidate> seeds;
    const int maxSeeds = std::max(1, options.maxSeeds);
    for (const auto& candidate : coarseCandidates) {
        bool overlapsChosen = false;
        for (const auto& seed : seeds) {
            if (std::abs(seed.dx - candidate.dx) <= 2 * refineRadius &&
                std::abs(seed.dy - candidate.dy) <= 2 * refineRadius) {
                overlapsChosen = true;
                break;
            }
        }
        if (overlapsChosen) continue;
        seeds.push_back(candidate);
        if (static_cast<int>(seeds.size()) >= maxSeeds) break;
    }

    std::map<std::pair<int, int>, Metrics> refined;
    for (const auto& seed : seeds) {
        const int dxLo = std::max(-dxLimit, seed.dx - refineRadius);
        const int dxHi = std::min(dxLimit, seed.dx + refineRadius);
        const int dyLo = std::max(dyMin, seed.dy - refineRadius);
        const int dyHi = std::min(dyMax, seed.dy + refineRadius);
        for (int dy = dyLo; dy <= dyHi; ++dy) {
            for (int dx = dxLo; dx <= dxHi; ++dx) {
                const Metrics metrics = evaluateShift(oldFull, newFull, dx, dy, options);
                if (!metrics.valid || metrics.informativeBands == 0) continue;
                auto& slot = refined[{dx, dy}];
                if (!slot.valid || metrics.error < slot.error) slot = metrics;
            }
        }
    }
    if (refined.empty()) {
        result.status = AlignmentStatus::InsufficientEvidence;
        return result;
    }

    std::vector<ShiftCandidate> all;
    all.reserve(refined.size());
    bool anyInformative = false;
    double lowestInformativeError = std::numeric_limits<double>::infinity();
    for (const auto& [shift, metrics] : refined) {
        all.push_back(makeCandidate(shift.first, shift.second, metrics));
        if (metrics.informativeBands > 0) {
            anyInformative = true;
            lowestInformativeError = std::min(lowestInformativeError, metrics.error);
        }
    }
    std::sort(all.begin(), all.end(), betterCandidate);

    std::vector<ShiftCandidate> eligibleCandidates;
    for (const auto& candidate : all) {
        if (eligible(candidate, options)) eligibleCandidates.push_back(candidate);
    }

    if (eligibleCandidates.empty()) {
        result.candidates = all;
        if (!all.empty()) {
            const auto& bestAny = all.front();
            result.error = bestAny.error;
            result.supportingBands = bestAny.supportingBands;
            result.supportingPixels = bestAny.supportingPixels;
            result.informativeBands = bestAny.informativeBands;
            result.overlapWidth = bestAny.overlapWidth;
            result.overlapHeight = bestAny.overlapHeight;
        }
        if (!anyInformative || lowestInformativeError == std::numeric_limits<double>::infinity())
            result.status = AlignmentStatus::InsufficientEvidence;
        else if (lowestInformativeError > options.maxMedianError)
            result.status = AlignmentStatus::NoOverlap;
        else
            result.status = AlignmentStatus::InsufficientEvidence;
        return result;
    }

    std::sort(eligibleCandidates.begin(), eligibleCandidates.end(), betterCandidate);
    const ShiftCandidate& best = eligibleCandidates.front();
    const int neighborhood = std::max(1, options.downsample);
    const ShiftCandidate* runnerUp = nullptr;
    std::vector<ShiftCandidate> tied;
    for (std::size_t i = 1; i < eligibleCandidates.size(); ++i) {
        const auto& candidate = eligibleCandidates[i];
        if (distance(best, candidate) <= neighborhood) continue;
        if (!runnerUp) runnerUp = &candidate;
        if (candidate.error <= best.error + options.tieTolerance) tied.push_back(candidate);
    }
    const double margin = runnerUp ? runnerUp->error - best.error : 255.0;

    result.candidates = eligibleCandidates;
    result.error = best.error;
    result.margin = margin;
    result.supportingBands = best.supportingBands;
    result.supportingPixels = best.supportingPixels;
    result.informativeBands = best.informativeBands;
    result.overlapWidth = best.overlapWidth;
    result.overlapHeight = best.overlapHeight;

    if (!tied.empty()) {
        result.confident = false;
        result.ambiguous = true;
        result.status = AlignmentStatus::Ambiguous;
        result.dx = 0;
        result.dy = 0;
        return result;
    }
    if (margin < options.minErrorMargin) {
        result.confident = false;
        result.ambiguous = true;
        result.status = AlignmentStatus::Ambiguous;
        result.dx = 0;
        result.dy = 0;
        return result;
    }
    result.confident = true;
    result.ambiguous = false;
    result.status = AlignmentStatus::Confident;
    result.dx = best.dx;
    result.dy = best.dy;
    return result;
}

}  // namespace alignment_detail

inline AlignmentResult alignFrames(const FrameBuffer& oldFrame, const FrameBuffer& newFrame,
                                   const PanelArea& movingArea,
                                   const AlignmentOptions& options = {}) {
    return alignment_detail::alignImpl(oldFrame, newFrame, movingArea, options);
}

inline AlignmentResult alignFrames(const FrameBuffer& oldFrame, const FrameBuffer& newFrame,
                                   const PanelInsets& insets,
                                   const AlignmentOptions& options = {}) {
    const int width = oldFrame.width - insets.left - insets.right;
    const int height = oldFrame.height - insets.top - insets.bottom;
    const PanelArea area{insets.left, insets.top, width, height};
    return alignment_detail::alignImpl(oldFrame, newFrame, area, options);
}

}  // namespace vf
