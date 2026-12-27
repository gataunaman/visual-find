#pragma once
// Pure deterministic model for search by visual example (PLANS.md P4, feature 38).
// The user crops a target icon; the model rejects near-uniform crops, builds a small set of
// scale variants and compares luminance + edge templates against candidate regions of the
// visible pane first and archived frames afterwards. Matches are suppressed when overlapping,
// adjacent real icons stay distinct, weak matches are reported as candidates, and navigation
// reuses the existing VisualRef spatial locator.
#include "alignment.hpp"
#include "document.hpp"
#include "raster.hpp"
#include "search.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace vf {

struct IconTemplate {
    int width{}, height{};
    std::vector<unsigned char> luma;  // row-major gray, 0..255
    bool valid() const {
        return width > 0 && height > 0 &&
               luma.size() == static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }
};

struct TemplateQuality {
    bool valid{};
    bool uniform{};
    bool tooSmall{};
    double mean{}, stddev{}, range{}, edgeEnergy{};
    std::wstring reason;
};

inline TemplateQuality analyzeIconTemplate(const IconTemplate& icon, double minStddev = 6.0,
                                           double minRange = 20.0, double minEdge = 2.0) {
    TemplateQuality quality;
    if (!icon.valid()) {
        quality.tooSmall = true;
        quality.reason = L"invalid template pixels";
        return quality;
    }
    if (icon.width < 4 || icon.height < 4) {
        quality.tooSmall = true;
        quality.uniform = true;
        quality.reason = L"crop too small to be an icon";
        return quality;
    }
    const int w = icon.width, h = icon.height;
    double sum = 0.0, minValue = 255.0, maxValue = 0.0;
    for (unsigned char value : icon.luma) {
        sum += value;
        minValue = std::min(minValue, double(value));
        maxValue = std::max(maxValue, double(value));
    }
    const double count = double(w) * double(h);
    quality.mean = sum / count;
    double variance = 0.0;
    for (unsigned char value : icon.luma) {
        const double d = double(value) - quality.mean;
        variance += d * d;
    }
    quality.stddev = std::sqrt(variance / count);
    quality.range = maxValue - minValue;
    double edgeSum = 0.0;
    std::size_t edgeCount = 0;
    for (int y = 1; y + 1 < h; ++y) {
        for (int x = 1; x + 1 < w; ++x) {
            const double gx = double(icon.luma[y * w + x + 1]) - double(icon.luma[y * w + x - 1]);
            const double gy = double(icon.luma[(y + 1) * w + x]) - double(icon.luma[(y - 1) * w + x]);
            edgeSum += std::sqrt(gx * gx + gy * gy);
            ++edgeCount;
        }
    }
    quality.edgeEnergy = edgeCount ? edgeSum / double(edgeCount) : 0.0;
    quality.uniform = quality.stddev < minStddev || quality.range < minRange ||
                      quality.edgeEnergy < minEdge;
    quality.valid = !quality.uniform;
    quality.reason = quality.valid ? L"ok" : L"crop is near-uniform";
    return quality;
}

inline std::optional<IconTemplate> cropIconTemplate(const FrameBuffer& frame, const CropRect& crop,
                                                    TemplateQuality* qualityOut = nullptr,
                                                    double minStddev = 6.0,
                                                    double minRange = 20.0,
                                                    double minEdge = 2.0) {
    IconTemplate icon;
    if (!frame.pixels || crop.width <= 0 || crop.height <= 0 || crop.x < 0 || crop.y < 0 ||
        crop.x + crop.width > frame.width || crop.y + crop.height > frame.height) {
        if (qualityOut) {
            *qualityOut = TemplateQuality{};
            qualityOut->tooSmall = true;
            qualityOut->uniform = true;
            qualityOut->reason = L"crop outside source frame";
        }
        return std::nullopt;
    }
    icon.width = crop.width;
    icon.height = crop.height;
    icon.luma.resize(static_cast<std::size_t>(crop.width) * static_cast<std::size_t>(crop.height));
    for (int y = 0; y < crop.height; ++y) {
        for (int x = 0; x < crop.width; ++x) {
            icon.luma[static_cast<std::size_t>(y) * crop.width + x] =
                raster_detail::rasterLumaAt(frame, crop.x + x, crop.y + y);
        }
    }
    const TemplateQuality quality = analyzeIconTemplate(icon, minStddev, minRange, minEdge);
    if (qualityOut) *qualityOut = quality;
    if (!quality.valid) return std::nullopt;
    return icon;
}

// Deterministic nearest-neighbor scale variant, so a fixture drawn with this same function
// matches its variant exactly.
inline IconTemplate scaleIconTemplate(const IconTemplate& icon, double scale) {
    IconTemplate result;
    if (!icon.valid() || !(scale > 0.0)) return result;
    result.width = std::max(1, static_cast<int>(std::lround(icon.width * scale)));
    result.height = std::max(1, static_cast<int>(std::lround(icon.height * scale)));
    result.luma.resize(static_cast<std::size_t>(result.width) * result.height);
    for (int y = 0; y < result.height; ++y) {
        int sy = static_cast<int>((double(y) + 0.5) * icon.height / result.height);
        sy = std::clamp(sy, 0, icon.height - 1);
        for (int x = 0; x < result.width; ++x) {
            int sx = static_cast<int>((double(x) + 0.5) * icon.width / result.width);
            sx = std::clamp(sx, 0, icon.width - 1);
            result.luma[static_cast<std::size_t>(y) * result.width + x] =
                icon.luma[static_cast<std::size_t>(sy) * icon.width + sx];
        }
    }
    return result;
}

struct VisualFrame {
    Id frameId{};
    FrameBuffer pixels;
    bool visiblePane{};  // visible pane frames always run before archived frames
    int dpiPercent{100};
};

enum class VisualMatchKind { Confirmed, Candidate };

struct VisualSearchOptions {
    std::vector<double> scales{0.75, 1.0, 1.25, 1.5};
    double minTemplateStddev{6.0};
    double minTemplateRange{20.0};
    double minTemplateEdge{2.0};
    double minRegionStddev{3.0};
    double strongThreshold{0.88};
    double candidateThreshold{0.68};
    double suppressOverlap{0.45};
    bool stopAfterVisibleMatch{true};
};

struct VisualMatch {
    Id frameId{};
    bool visiblePane{};
    double scale{1.0};
    int templateWidth{}, templateHeight{};
    Box box{};  // frame coordinates
    double score{}, luminanceScore{}, edgeScore{}, contrastScore{};
    VisualMatchKind kind{VisualMatchKind::Confirmed};
    Locator locator{};  // existing VisualRef spatial locator for navigation
    std::wstring label() const { return kind == VisualMatchKind::Confirmed ? L"match" : L"candidate"; }
};

struct ScaleProbe {
    double scale{1.0};
    int templateWidth{}, templateHeight{};
    int rawDetections{};
    int confirmed{};
    int candidates{};
};

struct VisualSearchResult {
    bool templateAccepted{};
    TemplateQuality templateQuality;
    std::vector<ScaleProbe> scaleProbes;
    std::vector<VisualMatch> matches;
    std::vector<Id> searchedFrames;  // actual order: visible pane first, archived afterwards
    int visibleFramesAvailable{};
    int archivedFramesAvailable{};
    int archivedFramesSearched{};
    bool archivedSkipped{};
};

namespace visual_detail {

inline Box visualBoxFromInts(int x, int y, int w, int h) {
    return Box{double(x), double(y), double(w), double(h)};
}
inline double overlapRatio(const Box& a, const Box& b) {
    const double left = std::max(a.x, b.x);
    const double top = std::max(a.y, b.y);
    const double right = std::min(a.x + a.width, b.x + b.width);
    const double bottom = std::min(a.y + a.height, b.y + b.height);
    if (right <= left || bottom <= top) return 0.0;
    const double inter = (right - left) * (bottom - top);
    const double areaA = a.width * a.height, areaB = b.width * b.height;
    const double smaller = std::min(areaA, areaB);
    return smaller > 0.0 ? inter / smaller : 0.0;
}
inline double boxIoU(const Box& a, const Box& b) {
    const double left = std::max(a.x, b.x);
    const double top = std::max(a.y, b.y);
    const double right = std::min(a.x + a.width, b.x + b.width);
    const double bottom = std::min(a.y + a.height, b.y + b.height);
    if (right <= left || bottom <= top) return 0.0;
    const double inter = (right - left) * (bottom - top);
    const double areaA = a.width * a.height, areaB = b.width * b.height;
    const double uni = areaA + areaB - inter;
    return uni > 0.0 ? inter / uni : 0.0;
}

struct PreparedIcon {
    int width{}, height{};
    std::vector<double> zeroMean;
    double zeroNormSq{};
    std::vector<double> gx, gy;
    double edgeNormSq{};
    double stddev{};
};

inline PreparedIcon prepare(const IconTemplate& icon) {
    PreparedIcon prepared;
    prepared.width = icon.width;
    prepared.height = icon.height;
    const int w = icon.width, h = icon.height;
    const std::size_t n = static_cast<std::size_t>(w) * h;
    double mean = 0.0;
    for (unsigned char v : icon.luma) mean += v;
    mean /= double(n);
    prepared.zeroMean.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        prepared.zeroMean[i] = double(icon.luma[i]) - mean;
        prepared.zeroNormSq += prepared.zeroMean[i] * prepared.zeroMean[i];
    }
    prepared.stddev = std::sqrt(prepared.zeroNormSq / double(n));
    prepared.gx.assign(n, 0.0);
    prepared.gy.assign(n, 0.0);
    for (int y = 1; y + 1 < h; ++y) {
        for (int x = 1; x + 1 < w; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * w + x;
            prepared.gx[i] = prepared.zeroMean[i + 1] - prepared.zeroMean[i - 1];
            prepared.gy[i] = prepared.zeroMean[i + w] - prepared.zeroMean[i - w];
            prepared.edgeNormSq += prepared.gx[i] * prepared.gx[i] + prepared.gy[i] * prepared.gy[i];
        }
    }
    return prepared;
}

struct FrameAnalysis {
    int width{}, height{};
    std::vector<double> luma;
    std::vector<double> integral, integralSq;
};

inline FrameAnalysis analyzeFrame(const FrameBuffer& frame) {
    FrameAnalysis analysis;
    if (!frame.pixels || frame.width <= 0 || frame.height <= 0) return analysis;
    analysis.width = frame.width;
    analysis.height = frame.height;
    const std::size_t n = static_cast<std::size_t>(frame.width) * frame.height;
    analysis.luma.resize(n);
    for (int y = 0; y < frame.height; ++y)
        for (int x = 0; x < frame.width; ++x)
            analysis.luma[static_cast<std::size_t>(y) * frame.width + x] =
                double(raster_detail::rasterLumaAt(frame, x, y));
    const int stride = frame.width + 1;
    analysis.integral.assign(static_cast<std::size_t>(stride) * (frame.height + 1), 0.0);
    analysis.integralSq.assign(static_cast<std::size_t>(stride) * (frame.height + 1), 0.0);
    for (int y = 0; y < frame.height; ++y) {
        double rowSum = 0.0, rowSumSq = 0.0;
        for (int x = 0; x < frame.width; ++x) {
            const double v = analysis.luma[static_cast<std::size_t>(y) * frame.width + x];
            rowSum += v;
            rowSumSq += v * v;
            analysis.integral[static_cast<std::size_t>(y + 1) * stride + (x + 1)] =
                analysis.integral[static_cast<std::size_t>(y) * stride + (x + 1)] + rowSum;
            analysis.integralSq[static_cast<std::size_t>(y + 1) * stride + (x + 1)] =
                analysis.integralSq[static_cast<std::size_t>(y) * stride + (x + 1)] + rowSumSq;
        }
    }
    return analysis;
}

inline double rectSum(const std::vector<double>& integral, int stride, int x, int y, int w,
                      int h) {
    const std::size_t a = static_cast<std::size_t>(y) * stride + x;
    const std::size_t b = static_cast<std::size_t>(y) * stride + (x + w);
    const std::size_t c = static_cast<std::size_t>(y + h) * stride + x;
    const std::size_t d = static_cast<std::size_t>(y + h) * stride + (x + w);
    return integral[d] - integral[b] - integral[c] + integral[a];
}

struct RawMatch {
    Id frameId{};
    bool visiblePane{};
    int frameOrder{};
    double scale{1.0};
    int tw{}, th{};
    Box box{};
    double score{}, ncc{}, edge{}, contrast{};
    VisualMatchKind kind{VisualMatchKind::Confirmed};
};

// Compares each scale variant at every candidate region of one frame and returns raw
// detections above the candidate threshold.
inline std::vector<RawMatch> scanFrame(const FrameAnalysis& analysis, Id frameId, bool visible,
                                       int frameOrder, const std::vector<PreparedIcon>& variants,
                                       const std::vector<double>& scales,
                                       const VisualSearchOptions& options,
                                       std::vector<ScaleProbe>& probes) {
    std::vector<RawMatch> raw;
    if (analysis.width <= 0 || analysis.height <= 0) return raw;
    const int stride = analysis.width + 1;
    const double strong = options.strongThreshold;
    const double weak = options.candidateThreshold;
    for (std::size_t s = 0; s < variants.size(); ++s) {
        const PreparedIcon& icon = variants[s];
        ScaleProbe& probe = probes[s];
        const int tw = icon.width, th = icon.height;
        if (tw < 3 || th < 3 || tw > analysis.width || th > analysis.height) continue;
        if (icon.zeroNormSq <= 0.0 || icon.stddev <= 0.0) continue;
        const double n = double(tw) * double(th);
        for (int y = 0; y + th <= analysis.height; ++y) {
            for (int x = 0; x + tw <= analysis.width; ++x) {
                const double sum = rectSum(analysis.integral, stride, x, y, tw, th);
                const double sumSq = rectSum(analysis.integralSq, stride, x, y, tw, th);
                const double meanR = sum / n;
                double varR = sumSq / n - meanR * meanR;
                if (varR <= 0.0) continue;
                const double stdR = std::sqrt(varR);
                if (stdR < options.minRegionStddev) continue;
                double dot = 0.0;
                for (int iy = 0; iy < th; ++iy) {
                    const double* region = analysis.luma.data() +
                                           static_cast<std::size_t>(y + iy) * analysis.width + x;
                    const double* tRow = icon.zeroMean.data() + static_cast<std::size_t>(iy) * tw;
                    for (int ix = 0; ix < tw; ++ix) dot += tRow[ix] * (region[ix] - meanR);
                }
                const double denom = std::sqrt(icon.zeroNormSq * varR * n);
                double ncc = denom > 1e-12 ? dot / denom : 0.0;
                ncc = std::clamp(ncc, -1.0, 1.0);
                double contrast = std::min(icon.stddev, stdR) / std::max(icon.stddev, stdR);
                contrast = std::clamp(contrast, 0.0, 1.0);
                double edgeDot = 0.0, regionEdgeNorm = 0.0;
                for (int iy = 1; iy + 1 < th; ++iy) {
                    for (int ix = 1; ix + 1 < tw; ++ix) {
                        const std::size_t ti = static_cast<std::size_t>(iy) * tw + ix;
                        const int fy = y + iy, fx = x + ix;
                        const double gxr = analysis.luma[static_cast<std::size_t>(fy) * analysis.width + fx + 1] -
                                           analysis.luma[static_cast<std::size_t>(fy) * analysis.width + fx - 1];
                        const double gyr = analysis.luma[static_cast<std::size_t>(fy + 1) * analysis.width + fx] -
                                           analysis.luma[static_cast<std::size_t>(fy - 1) * analysis.width + fx];
                        edgeDot += icon.gx[ti] * gxr + icon.gy[ti] * gyr;
                        regionEdgeNorm += gxr * gxr + gyr * gyr;
                    }
                }
                double edge = 0.0;
                if (icon.edgeNormSq > 1e-9 && regionEdgeNorm > 1e-9)
                    edge = edgeDot / std::sqrt(icon.edgeNormSq * regionEdgeNorm);
                edge = std::clamp(edge, 0.0, 1.0);
                const double score = std::clamp(0.55 * ncc + 0.20 * edge + 0.25 * contrast,
                                                0.0, 1.0);
                if (score < weak) continue;
                RawMatch match;
                match.frameId = frameId;
                match.visiblePane = visible;
                match.frameOrder = frameOrder;
                match.scale = scales[s];
                match.tw = tw;
                match.th = th;
                match.box = visualBoxFromInts(x, y, tw, th);
                match.score = score;
                match.ncc = ncc;
                match.edge = edge;
                match.contrast = contrast;
                match.kind = score >= strong ? VisualMatchKind::Confirmed
                                             : VisualMatchKind::Candidate;
                ++probe.rawDetections;
                raw.push_back(match);
            }
        }
    }
    return raw;
}

}  // namespace visual_detail

inline std::vector<VisualMatch> suppressOverlappingMatches(std::vector<visual_detail::RawMatch> raw,
                                                            double suppressOverlap) {
    std::sort(raw.begin(), raw.end(), [](const visual_detail::RawMatch& a,
                                         const visual_detail::RawMatch& b) {
        if (a.frameOrder != b.frameOrder) return a.frameOrder < b.frameOrder;
        if (a.score != b.score) return a.score > b.score;
        if (a.scale != b.scale) return a.scale < b.scale;
        if (a.box.y != b.box.y) return a.box.y < b.box.y;
        return a.box.x < b.box.x;
    });
    std::vector<visual_detail::RawMatch> accepted;
    for (const auto& candidate : raw) {
        bool suppressed = false;
        for (const auto& kept : accepted) {
            if (kept.frameOrder != candidate.frameOrder) continue;
            if (visual_detail::overlapRatio(kept.box, candidate.box) > suppressOverlap) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed) accepted.push_back(candidate);
    }
    // Present results in reading order: visible frames first, then by spatial position.
    std::sort(accepted.begin(), accepted.end(), [](const visual_detail::RawMatch& a,
                                                   const visual_detail::RawMatch& b) {
        if (a.frameOrder != b.frameOrder) return a.frameOrder < b.frameOrder;
        if (a.box.y != b.box.y) return a.box.y < b.box.y;
        if (a.box.x != b.box.x) return a.box.x < b.box.x;
        if (a.score != b.score) return a.score > b.score;
        return a.scale < b.scale;
    });
    std::vector<VisualMatch> matches;
    Id anchor = 1;
    for (const auto& entry : accepted) {
        VisualMatch match;
        match.frameId = entry.frameId;
        match.visiblePane = entry.visiblePane;
        match.scale = entry.scale;
        match.templateWidth = entry.tw;
        match.templateHeight = entry.th;
        match.box = entry.box;
        match.score = entry.score;
        match.luminanceScore = entry.ncc;
        match.edgeScore = entry.edge;
        match.contrastScore = entry.contrast;
        match.kind = entry.kind;
        match.locator = VisualRef{entry.frameId, anchor++,
                                  static_cast<std::int64_t>(std::llround(entry.box.x)),
                                  static_cast<std::int64_t>(std::llround(entry.box.y)),
                                  entry.tw, entry.th};
        matches.push_back(std::move(match));
    }
    return matches;
}

inline VisualSearchResult searchVisualExample(const FrameBuffer& cropSource, const CropRect& crop,
                                              const std::vector<VisualFrame>& frames,
                                              const VisualSearchOptions& options = {}) {
    VisualSearchResult result;
    TemplateQuality quality;
    const auto icon = cropIconTemplate(cropSource, crop, &quality, options.minTemplateStddev,
                                       options.minTemplateRange, options.minTemplateEdge);
    result.templateQuality = quality;
    if (!icon) return result;
    result.templateAccepted = true;

    // Build scale variants and probes. `activeScales` and `prepared` stay index-aligned.
    std::vector<visual_detail::PreparedIcon> prepared;
    std::vector<double> activeScales;
    std::vector<int> activeWidths, activeHeights;
    result.scaleProbes.reserve(options.scales.size());
    for (double scale : options.scales) {
        const IconTemplate variant = scaleIconTemplate(*icon, scale);
        ScaleProbe probe;
        probe.scale = scale;
        probe.templateWidth = variant.width;
        probe.templateHeight = variant.height;
        result.scaleProbes.push_back(probe);
        if (variant.valid() && variant.width >= 3 && variant.height >= 3) {
            activeScales.push_back(scale);
            prepared.push_back(visual_detail::prepare(variant));
            activeWidths.push_back(variant.width);
            activeHeights.push_back(variant.height);
        }
    }

    // Priority order: visible pane frames first, archived frames afterwards (stable within each).
    std::vector<const VisualFrame*> ordered;
    for (const auto& frame : frames) if (frame.visiblePane) ordered.push_back(&frame);
    for (const auto& frame : frames) if (!frame.visiblePane) ordered.push_back(&frame);
    for (const auto& frame : frames) {
        if (frame.visiblePane) ++result.visibleFramesAvailable;
        else ++result.archivedFramesAvailable;
    }
    std::vector<visual_detail::RawMatch> raw;
    std::vector<Id> searched;
    int order = 0;
    bool anyVisibleMatch = false;
    for (const VisualFrame* frame : ordered) {
        const bool visible = frame->visiblePane;
        if (!visible && options.stopAfterVisibleMatch && anyVisibleMatch) {
            result.archivedSkipped = true;
            break;
        }
        const auto analysis = visual_detail::analyzeFrame(frame->pixels);
        if (analysis.width <= 0 || analysis.height <= 0) continue;
        std::vector<ScaleProbe> frameProbes;
        frameProbes.reserve(activeScales.size());
        for (std::size_t i = 0; i < activeScales.size(); ++i) {
            ScaleProbe probe;
            probe.scale = activeScales[i];
            probe.templateWidth = activeWidths[i];
            probe.templateHeight = activeHeights[i];
            frameProbes.push_back(probe);
        }
        auto found = visual_detail::scanFrame(analysis, frame->frameId, visible, order,
                                              prepared, activeScales, options, frameProbes);
        for (const auto& frameProbe : frameProbes) {
            for (auto& probe : result.scaleProbes) {
                if (probe.scale == frameProbe.scale) {
                    probe.rawDetections += frameProbe.rawDetections;
                    break;
                }
            }
        }
        if (visible && !found.empty()) anyVisibleMatch = true;
        for (auto& match : found) raw.push_back(std::move(match));
        searched.push_back(frame->frameId);
        if (!visible) ++result.archivedFramesSearched;
        ++order;
    }
    result.searchedFrames = searched;
    result.matches = suppressOverlappingMatches(std::move(raw), options.suppressOverlap);
    for (const auto& match : result.matches) {
        for (auto& probe : result.scaleProbes) {
            if (probe.scale != match.scale) continue;
            if (match.kind == VisualMatchKind::Confirmed) ++probe.confirmed;
            else ++probe.candidates;
            break;
        }
    }
    return result;
}

struct VisualGroundTruth {
    Id frameId{};
    Box box{};
    double scale{1.0};
    bool enabled{true};
    bool disabled{false};
    std::wstring label;
};

struct ScaleReport {
    double scale{1.0};
    int templateWidth{}, templateHeight{};
    int confirmed{}, candidates{};
    int groundTruth{}, truePositives{}, falsePositives{}, falseNegatives{};
    double precision{}, recall{};
};

inline std::vector<ScaleReport> evaluateVisualMatches(const VisualSearchResult& result,
                                                      const std::vector<VisualGroundTruth>& truth,
                                                      double iouThreshold = 0.5) {
    std::vector<ScaleReport> reports;
    const double scaleTolerance = 0.02;
    for (const auto& probe : result.scaleProbes) {
        ScaleReport report;
        report.scale = probe.scale;
        report.templateWidth = probe.templateWidth;
        report.templateHeight = probe.templateHeight;
        report.candidates = probe.candidates;
        std::vector<bool> used(truth.size(), false);
        for (const auto& match : result.matches) {
            if (match.kind != VisualMatchKind::Confirmed) continue;
            if (std::abs(match.scale - probe.scale) > 1e-6) continue;
            int best = -1;
            double bestIoU = iouThreshold;
            for (std::size_t i = 0; i < truth.size(); ++i) {
                if (truth[i].frameId != match.frameId) continue;
                const double iou = visual_detail::boxIoU(match.box, truth[i].box);
                if (iou >= bestIoU && !used[i]) { best = int(i); bestIoU = iou; }
            }
            if (best >= 0 && truth[best].enabled &&
                std::abs(truth[best].scale - probe.scale) <= scaleTolerance) {
                used[best] = true;
                ++report.truePositives;
            } else {
                ++report.falsePositives;
            }
        }
        for (std::size_t i = 0; i < truth.size(); ++i) {
            if (!truth[i].enabled) continue;
            if (std::abs(truth[i].scale - probe.scale) > scaleTolerance) continue;
            ++report.groundTruth;
            if (!used[i]) ++report.falseNegatives;
        }
        report.confirmed = report.truePositives + report.falsePositives;
        const int predicted = report.truePositives + report.falsePositives;
        report.precision = predicted > 0 ? double(report.truePositives) / double(predicted) : 0.0;
        const int actual = report.truePositives + report.falseNegatives;
        report.recall = actual > 0 ? double(report.truePositives) / double(actual) : 0.0;
        reports.push_back(report);
    }
    return reports;
}

inline double visualBoxIoU(const Box& a, const Box& b) { return visual_detail::boxIoU(a, b); }

}  // namespace vf
