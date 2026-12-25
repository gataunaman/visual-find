#pragma once
// Pure models for searching a document that exposes only pixels (PLANS.md P1, features 9-18).
// No Win32 capture or OCR engine objects live here: callers supply frames, recognized crop
// output and commands, which keeps movement/alignment/index tests deterministic and replayable.
#include "alignment.hpp"
#include "coverage.hpp"
#include "document.hpp"
#include "progress.hpp"
#include "scan_controller.hpp"
#include "search.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Feature 9 - identify the panel that actually moves
// ---------------------------------------------------------------------------------------------

// Pixel regions outside the moving interior that must stay still: fixed chrome/adjacent panes.
// `parent` regions sit outside the target pane and catch unexpected outer-page motion once a
// nested child has reached its own end.
struct PanelGeometry {
    PanelArea moving{};
    std::vector<PanelArea> adjacent;
    std::vector<PanelArea> parent;
};

struct PanelMotionCheck {
    bool interiorMoved{};
    bool interiorStill{};
    bool adjacentStill{true};
    bool parentMoved{};
    bool accepted{};
    int dx{};
    int dy{};
    AlignmentStatus alignmentStatus{AlignmentStatus::InvalidInput};
    double interiorError{};
    double worstAdjacentDiff{};
    double worstParentDiff{};
};

namespace raster_detail {
inline unsigned char rasterLumaAt(const FrameBuffer& frame, int x, int y) {
    const int stride = frame.stride > 0 ? frame.stride : frame.width * 4;
    const unsigned char* pixel = frame.pixels + static_cast<std::size_t>(y) * stride +
                                 static_cast<std::size_t>(x) * 4;
    return static_cast<unsigned char>((unsigned(pixel[2]) * 77u + unsigned(pixel[1]) * 150u +
                                       unsigned(pixel[0]) * 29u) >> 8);
}
inline bool areaInside(const FrameBuffer& frame, const PanelArea& area) {
    return frame.pixels && area.width > 0 && area.height > 0 && area.x >= 0 && area.y >= 0 &&
           area.x + area.width <= frame.width && area.y + area.height <= frame.height;
}
inline double meanAbsDiff(const FrameBuffer& a, const FrameBuffer& b, const PanelArea& area) {
    if (!areaInside(a, area) || !areaInside(b, area) || a.width != b.width || a.height != b.height)
        return std::numeric_limits<double>::infinity();
    long long sum = 0;
    long long count = 0;
    // Sample every second pixel in both axes; adjacent-still checks only need robust motion evidence.
    for (int y = area.y; y < area.y + area.height; y += 2) {
        for (int x = area.x; x < area.x + area.width; x += 2) {
            sum += std::abs(int(rasterLumaAt(a, x, y)) - int(rasterLumaAt(b, x, y)));
            ++count;
        }
    }
    return count > 0 ? double(sum) / double(count) : 0.0;
}
inline bool signMatchesDirection(int dy, SearchDirection expected, bool checkDirection) {
    if (!checkDirection) return dy != 0;
    return expected == SearchDirection::Down ? dy > 0 : dy < 0;
}
}  // namespace raster_detail

// Verifies that the target interior translated in the expected direction and stationary
// surroundings did not move. A scrollbar moving by itself is never evidence: only pixels decide.
inline PanelMotionCheck verifyPanelMotion(const FrameBuffer& previous, const FrameBuffer& current,
                                          const PanelGeometry& geometry,
                                          SearchDirection expected = SearchDirection::Down,
                                          bool checkDirection = true,
                                          const AlignmentOptions& options = {},
                                          double stillTolerance = 3.0) {
    PanelMotionCheck check;
    const AlignmentResult aligned = alignFrames(previous, current, geometry.moving, options);
    check.alignmentStatus = aligned.status;
    check.interiorError = aligned.error;
    check.dx = aligned.dx;
    check.dy = aligned.dy;
    check.interiorMoved = aligned.confident && aligned.dx == 0 &&
                          raster_detail::signMatchesDirection(aligned.dy, expected, checkDirection);
    check.interiorStill = aligned.status == AlignmentStatus::Confident && aligned.dy == 0;
    if (aligned.status == AlignmentStatus::Ambiguous ||
        aligned.status == AlignmentStatus::InsufficientEvidence) {
        // A stationary observation with strong evidence but no shift is still useful: it is how
        // repeated captures justify stopping. Distinguish it only when the frame matches exactly.
        if (raster_detail::meanAbsDiff(previous, current, geometry.moving) <= stillTolerance)
            check.interiorStill = true;
    }
    for (const auto& area : geometry.adjacent) {
        const double diff = raster_detail::meanAbsDiff(previous, current, area);
        check.worstAdjacentDiff = std::max(check.worstAdjacentDiff, diff);
        if (diff > stillTolerance) check.adjacentStill = false;
    }
    for (const auto& area : geometry.parent) {
        const double diff = raster_detail::meanAbsDiff(previous, current, area);
        check.worstParentDiff = std::max(check.worstParentDiff, diff);
        if (diff > stillTolerance) check.parentMoved = true;
    }
    check.accepted = check.interiorMoved && check.adjacentStill && !check.parentMoved;
    return check;
}

// A compact baseline of interior + adjacent samples captured before requested movement. First
// movement is verified against this baseline so a moving parent cannot masquerade as the child.
class PanelMotionBaseline {
    Id pane_{};
    PanelGeometry geometry_;
    int width_{}, height_{};
    std::vector<unsigned char> pixels_;
    Id adjacentPane_{};
    bool valid_{};
public:
    bool capture(Id pane, const FrameBuffer& frame, const PanelGeometry& geometry) {
        if (!frame.pixels || frame.width <= 0 || frame.height <= 0) return false;
        const int stride = frame.stride > 0 ? frame.stride : frame.width * 4;
        if (stride < frame.width * 4) return false;
        pane_ = pane;
        geometry_ = geometry;
        width_ = frame.width;
        height_ = frame.height;
        pixels_.resize(static_cast<std::size_t>(width_) * height_ * 4);
        for (int y = 0; y < height_; ++y)
            std::copy_n(frame.pixels + static_cast<std::size_t>(y) * stride,
                        static_cast<std::size_t>(width_) * 4,
                        pixels_.data() + static_cast<std::size_t>(y) * width_ * 4);
        valid_ = true;
        return true;
    }
    FrameBuffer view() const {
        return valid_ ? FrameBuffer{pixels_.data(), width_, height_, 0} : FrameBuffer{};
    }
    Id pane() const { return pane_; }
    bool valid() const { return valid_; }
    const PanelGeometry& geometry() const { return geometry_; }
    void setAdjacentPane(Id pane) { adjacentPane_ = pane; }
    Id adjacentPane() const { return adjacentPane_; }
    PanelMotionCheck verify(const FrameBuffer& current, SearchDirection expected,
                            const AlignmentOptions& options = {}) const {
        return verifyPanelMotion(view(), current, geometry_, expected, true, options);
    }
};

// ---------------------------------------------------------------------------------------------
// Feature 12 - OCR only what changed
// ---------------------------------------------------------------------------------------------

struct CropRect {
    int x{}, y{}, width{}, height{};
    bool operator==(const CropRect&) const = default;
};

inline long long cropArea(const CropRect& crop) {
    return crop.width > 0 && crop.height > 0
        ? static_cast<long long>(crop.width) * crop.height : 0;
}
inline std::optional<CropRect> intersectCrop(const CropRect& a, const CropRect& b) {
    const int left = std::max(a.x, b.x);
    const int top = std::max(a.y, b.y);
    const int right = std::min(a.x + a.width, b.x + b.width);
    const int bottom = std::min(a.y + a.height, b.y + b.height);
    if (right <= left || bottom <= top) return std::nullopt;
    return CropRect{left, top, right - left, bottom - top};
}
inline CropRect uniteCrop(const CropRect& a, const CropRect& b) {
    const int left = std::min(a.x, b.x);
    const int top = std::min(a.y, b.y);
    const int right = std::max(a.x + a.width, b.x + b.width);
    const int bottom = std::max(a.y + a.height, b.y + b.height);
    return CropRect{left, top, right - left, bottom - top};
}
inline CropRect expandCrop(CropRect crop, int left, int top, int right, int bottom,
                           const CropRect& limit) {
    crop.x -= left;
    crop.y -= top;
    crop.width += left + right;
    crop.height += top + bottom;
    if (const auto clipped = intersectCrop(crop, limit)) return *clipped;
    return CropRect{};
}
inline std::vector<CropRect> mergeCrops(std::vector<CropRect> crops) {
    std::vector<CropRect> result;
    for (const auto& candidate : crops) {
        if (cropArea(candidate) <= 0) continue;
        bool merged = false;
        for (auto& existing : result) {
            // Merge overlapping or touching rectangles; neighboring dirty regions become one crop.
            if (candidate.x <= existing.x + existing.width &&
                existing.x <= candidate.x + candidate.width &&
                candidate.y <= existing.y + existing.height &&
                existing.y <= candidate.y + candidate.height) {
                existing = uniteCrop(existing, candidate);
                merged = true;
                break;
            }
        }
        if (merged) {
            // A union may now touch an earlier crop; merge until stable.
            bool changed = true;
            while (changed) {
                changed = false;
                for (std::size_t i = 0; i < result.size() && !changed; ++i) {
                    for (std::size_t j = i + 1; j < result.size(); ++j) {
                        const auto& a = result[i];
                        const auto& b = result[j];
                        if (a.x <= b.x + b.width && b.x <= a.x + a.width &&
                            a.y <= b.y + b.height && b.y <= a.y + a.height) {
                            result[i] = uniteCrop(a, b);
                            result.erase(result.begin() + static_cast<std::ptrdiff_t>(j));
                            changed = true;
                            break;
                        }
                    }
                }
            }
        } else {
            result.push_back(candidate);
        }
    }
    std::sort(result.begin(), result.end(), [](const CropRect& a, const CropRect& b) {
        if (a.y != b.y) return a.y < b.y;
        if (a.x != b.x) return a.x < b.x;
        if (a.width != b.width) return a.width < b.width;
        return a.height < b.height;
    });
    return result;
}

struct IncrementalOcrPlan {
    bool fullPanel{};
    bool reusedOverlap{};
    bool overlapAgrees{true};
    int dy{};
    std::vector<CropRect> crops;  // frame coordinates, padded for seam reconciliation
    long long submittedPixels{};
    long long fullPanelPixels{};
};

// Compares old pixel (x, y + dy) with new pixel (x, y) over the valid overlap. Used before
// reusing overlap; any changed fraction above `maxFraction` forces recognition of the change.
inline bool overlapPixelsAgree(const FrameBuffer& previous, const FrameBuffer& current,
                               const PanelArea& moving, int dy,
                               double tolerance = 10.0, double maxFraction = 0.02) {
    if (!raster_detail::areaInside(previous, moving) ||
        !raster_detail::areaInside(current, moving) ||
        previous.width != current.width || previous.height != current.height)
        return false;
    const int yStart = std::max(0, -dy);
    const int yEnd = std::min(moving.height, moving.height - dy);
    if (yEnd <= yStart) return false;
    long long different = 0;
    long long total = 0;
    for (int y = yStart; y < yEnd; ++y) {
        const int oldY = moving.y + y + dy;
        const int newY = moving.y + y;
        for (int x = moving.x; x < moving.x + moving.width; ++x) {
            const int a = raster_detail::rasterLumaAt(previous, x, oldY);
            const int b = raster_detail::rasterLumaAt(current, x, newY);
            ++total;
            if (std::abs(a - b) > tolerance) ++different;
        }
    }
    if (total == 0) return false;
    return double(different) / double(total) <= maxFraction;
}

// Finds bounding boxes of changed content inside the overlap of two shifted frames. Narrow
// caret-sized blinks are filtered out so a blinking cursor never erases an entire row.
inline std::vector<CropRect> detectChangedRegions(const FrameBuffer& previous,
                                                  const FrameBuffer& current,
                                                  const PanelArea& moving, int dy,
                                                  double tolerance = 10.0,
                                                  int minimumWidth = 4,
                                                  long long minimumArea = 64) {
    std::vector<CropRect> regions;
    if (!raster_detail::areaInside(previous, moving) ||
        !raster_detail::areaInside(current, moving) ||
        previous.width != current.width || previous.height != current.height)
        return regions;
    const int yStart = std::max(0, -dy);
    const int yEnd = std::min(moving.height, moving.height - dy);
    if (yEnd <= yStart) return regions;
    struct RowSpan { int y; int left; int right; };
    std::vector<RowSpan> spans;
    for (int y = yStart; y < yEnd; ++y) {
        int left = std::numeric_limits<int>::max();
        int right = -1;
        const int oldY = moving.y + y + dy;
        const int newY = moving.y + y;
        for (int x = moving.x; x < moving.x + moving.width; ++x) {
            if (std::abs(int(raster_detail::rasterLumaAt(previous, x, oldY)) -
                         int(raster_detail::rasterLumaAt(current, x, newY))) > tolerance) {
                left = std::min(left, x);
                right = std::max(right, x);
            }
        }
        if (right >= left) spans.push_back({newY, left, right + 1});
    }
    // Group vertically adjacent rows whose changed x range overlaps.
    std::vector<CropRect> groups;
    for (const auto& span : spans) {
        bool joined = false;
        for (auto& group : groups) {
            const int groupBottom = group.y + group.height;
            const int groupRight = group.x + group.width;
            if (span.y <= groupBottom && group.x <= span.right && span.left <= groupRight) {
                const int oldRight = groupRight;
                group.x = std::min(group.x, span.left);
                group.width = std::max(oldRight, span.right) - group.x;
                group.height = span.y + 1 - group.y;
                joined = true;
                break;
            }
        }
        if (!joined) groups.push_back(CropRect{span.left, span.y, span.right - span.left, 1});
    }
    for (const auto& group : groups) {
        const long long area = cropArea(group);
        if (group.width < minimumWidth || area < minimumArea) continue;  // caret blink mask
        regions.push_back(group);
    }
    std::sort(regions.begin(), regions.end(), [](const CropRect& a, const CropRect& b) {
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });
    return regions;
}

// Plans recognition of only the newly exposed band plus dirty overlap regions. For a verified
// downward displacement `dy` in an interior of height H, new content is [H-dy, H); its top is
// padded by roughly two measured text-line heights for seam reconciliation.
inline IncrementalOcrPlan planIncrementalOcr(int frameWidth, int frameHeight,
                                             const PanelInsets& insets, int dy, int lineHeight,
                                             const std::vector<CropRect>& changed = {},
                                             bool overlapAgrees = true,
                                             long long fullPanelThresholdPercent = 85) {
    IncrementalOcrPlan plan;
    plan.dy = dy;
    plan.overlapAgrees = overlapAgrees;
    const int movingWidth = frameWidth - insets.left - insets.right;
    const int movingHeight = frameHeight - insets.top - insets.bottom;
    if (movingWidth <= 0 || movingHeight <= 0) return plan;
    const CropRect panel{insets.left, insets.top, movingWidth, movingHeight};
    plan.fullPanelPixels = cropArea(panel);
    const auto makeFull = [&]() {
        plan.fullPanel = true;
        plan.crops = {panel};
        plan.submittedPixels = plan.fullPanelPixels;
        plan.reusedOverlap = false;
    };
    if (!overlapAgrees) {
        makeFull();
        return plan;
    }
    std::vector<CropRect> raw;
    const int pad = std::max(0, lineHeight) * 2;
    if (dy != 0) {
        if (std::abs(dy) >= movingHeight) {
            makeFull();
            return plan;
        }
        int bandTop = 0, bandBottom = 0;
        if (dy > 0) {
            bandTop = std::max(0, movingHeight - dy - pad);
            bandBottom = movingHeight;
        } else {
            bandTop = 0;
            bandBottom = std::min(movingHeight, -dy + pad);
        }
        raw.push_back(CropRect{panel.x, panel.y + bandTop, movingWidth, bandBottom - bandTop});
    }
    for (const auto& region : changed) {
        if (const auto clipped = intersectCrop(region, panel)) {
            const CropRect padded = expandCrop(*clipped, 0, std::max(0, lineHeight / 2),
                                               0, std::max(0, lineHeight / 2), panel);
            if (cropArea(padded) > 0) raw.push_back(padded);
        }
    }
    if (raw.empty()) {
        plan.reusedOverlap = true;
        return plan;
    }
    plan.crops = mergeCrops(std::move(raw));
    long long total = 0;
    for (const auto& crop : plan.crops) total += cropArea(crop);
    if (total * 100 >= plan.fullPanelPixels * fullPanelThresholdPercent) {
        makeFull();
        return plan;
    }
    plan.submittedPixels = total;
    plan.reusedOverlap = !plan.crops.empty();
    return plan;
}

// Translates crop-local recognized word boxes (relative to the crop origin in frame pixels) into
// frame coordinates. Scale factors keep the OCR engine's image scale separate from the screen.
inline std::vector<Word> cropWordsToFrame(const std::vector<Word>& words, const CropRect& crop,
                                          double scaleX = 1.0, double scaleY = 1.0) {
    std::vector<Word> result;
    result.reserve(words.size());
    for (auto word : words) {
        word.bounds.x = double(crop.x) + word.bounds.x * scaleX;
        word.bounds.y = double(crop.y) + word.bounds.y * scaleY;
        word.bounds.width *= scaleX;
        word.bounds.height *= scaleY;
        result.push_back(std::move(word));
    }
    return result;
}

// ---------------------------------------------------------------------------------------------
// Feature 13 - separate stationary controls from document text
// ---------------------------------------------------------------------------------------------

struct StickyLine {
    Id trackId{};          // 0 for a fresh observation; stable track identity afterwards
    std::wstring text;
    Box frameBox;          // frame coordinates
};

// Classifies lines as a fixed/sticky layer or moving in-flow content after evidence from more
// than one accepted movement. A sticky section title may change text while staying in place; its
// fixed observation is replaced. Flow content discovered elsewhere is never discarded.
class StickyLayerTracker {
    int evidenceRequired_;
    double boxTolerance_;
    int acceptedMovements_{};
    int lastObservedDy_{};
    std::uint64_t observations_{};
    Id nextTrackId_{1};
    struct Track {
        Id id{};
        std::wstring text;
        Box lastBox{};
        std::uint64_t lastObservation{};
        int stationaryEvidence{};
        int movingEvidence{};
        bool pendingFixed{};
        bool fixed{};
        bool moved{};
    };
    std::vector<Track> tracks_;
    std::vector<StickyLine> fixedLayer_;
    double xOverlap(const Box& a, const Box& b) const {
        const double left = std::max(a.x, b.x);
        const double right = std::min(a.x + a.width, b.x + b.width);
        return right > left ? right - left : 0.0;
    }
    double yOverlap(const Box& a, const Box& b) const {
        const double top = std::max(a.y, b.y);
        const double bottom = std::min(a.y + a.height, b.y + b.height);
        return bottom > top ? bottom - top : 0.0;
    }
    static bool sameText(const std::wstring& a, const std::wstring& b) {
        return normalize(a) == normalize(b);
    }
public:
    struct Outcome {
        std::vector<StickyLine> flow;      // lines to index as in-flow document text
        std::vector<StickyLine> fixed;     // current fixed layer observations
        std::vector<StickyLine> newlyFixed;
        std::vector<StickyLine> suppressed; // stationary candidates not yet classified
    };

    StickyLayerTracker(int evidenceRequired = 2, double boxTolerance = 4.0)
        : evidenceRequired_(std::max(1, evidenceRequired)), boxTolerance_(boxTolerance) {}

    int acceptedMovements() const { return acceptedMovements_; }
    int evidenceRequired() const { return evidenceRequired_; }
    const std::vector<StickyLine>& fixedLayer() const { return fixedLayer_; }
    bool isFixed(const std::wstring& text, const Box& frameBox) const {
        for (const auto& line : fixedLayer_)
            if (sameText(line.text, text) && yOverlap(line.frameBox, frameBox) > 0 &&
                xOverlap(line.frameBox, frameBox) > 0)
                return true;
        return false;
    }

    // `lastDy` is the signed document displacement since the previous observation (positive for
    // downward scrolling). Initial observation passes 0.
    Outcome observe(const std::vector<StickyLine>& lines, int lastDy) {
        lastObservedDy_ = lastDy;
        const std::uint64_t observation = ++observations_;
        const bool movement = std::abs(lastDy) > std::max(1, int(boxTolerance_));
        if (movement) ++acceptedMovements_;
        Outcome outcome;
        std::vector<bool> trackUpdated(tracks_.size(), false);
        for (const auto& line : lines) {
            if (line.frameBox.width <= 0 || line.frameBox.height <= 0) continue;
            // Match by text and predicted position: a moving line shifts by -dy, a sticky line
            // stays at the same screen position. Sticky replacement matches by frame overlap.
            int best = -1;
            double bestScore = std::numeric_limits<double>::max();
            for (std::size_t i = 0; i < tracks_.size(); ++i) {
                const Track& track = tracks_[i];
                if (trackUpdated[i]) continue;
                // Evidence only accumulates from consecutive observations of the same physical
                // line; a repeated word appearing at the same screen position many movements
                // later is a different document row, not a stationary control.
                if (track.lastObservation + 1 != observation) continue;
                if (!sameText(track.text, line.text)) continue;
                // A moving line shifts by -dy; a fixed or still-unclassified stationary candidate
                // stays at the same screen position. Match whichever prediction is closer.
                const double movingPrediction = track.lastBox.y - lastDy;
                const double stationaryPrediction = track.lastBox.y;
                const double score = std::min(std::abs(line.frameBox.y - movingPrediction),
                                              std::abs(line.frameBox.y - stationaryPrediction));
                if (score > std::max(boxTolerance_, line.frameBox.height * 0.6)) continue;
                if (score < bestScore) { best = int(i); bestScore = score; }
            }
            if (best < 0 && !movement) {
                // No displacement yet: same text at nearly the same place is the same line.
                for (std::size_t i = 0; i < tracks_.size(); ++i) {
                    const Track& track = tracks_[i];
                    if (trackUpdated[i] || track.lastObservation + 1 != observation ||
                        !sameText(track.text, line.text)) continue;
                    const double score = std::abs(line.frameBox.y - track.lastBox.y);
                    if (score <= boxTolerance_ && score < bestScore) { best = int(i); bestScore = score; }
                }
            }
            if (best < 0 && movement) {
                // A fixed observation can change its text while staying in the same frame box
                // (sticky section title). Replace it rather than inventing a moving heading.
                for (std::size_t i = 0; i < tracks_.size(); ++i) {
                    const Track& track = tracks_[i];
                    if (trackUpdated[i] || !track.fixed) continue;
                    const double ov = yOverlap(track.lastBox, line.frameBox);
                    if (ov >= std::min(track.lastBox.height, line.frameBox.height) * 0.5 &&
                        xOverlap(track.lastBox, line.frameBox) >= 8.0) {
                        const double score = std::abs(line.frameBox.y - track.lastBox.y);
                        if (score < bestScore) { best = int(i); bestScore = score; }
                    }
                }
            }
            if (best >= 0) {
                Track& track = tracks_[best];
                trackUpdated[best] = true;
                const bool sameBox = std::abs(line.frameBox.y - track.lastBox.y) <= boxTolerance_ &&
                                     std::abs(line.frameBox.x - track.lastBox.x) <= boxTolerance_;
                if (movement) {
                    if (sameBox) ++track.stationaryEvidence;
                    else ++track.movingEvidence;
                    track.moved = track.moved || !sameBox;
                    if (!track.fixed && track.stationaryEvidence >= evidenceRequired_ &&
                        track.movingEvidence == 0 && acceptedMovements_ >= evidenceRequired_) {
                        track.fixed = true;
                        track.pendingFixed = false;
                        outcome.newlyFixed.push_back(StickyLine{track.id, line.text, line.frameBox});
                    }
                }
                track.text = line.text;
                track.lastBox = line.frameBox;
                track.lastObservation = observation;
                if (track.fixed) {
                    outcome.fixed.push_back(StickyLine{track.id, line.text, line.frameBox});
                } else if (track.pendingFixed || (track.stationaryEvidence > 0 &&
                                                  track.movingEvidence == 0 && acceptedMovements_ >= 1 &&
                                                  track.stationaryEvidence < evidenceRequired_)) {
                    track.pendingFixed = true;
                    outcome.suppressed.push_back(StickyLine{track.id, line.text, line.frameBox});
                } else {
                    outcome.flow.push_back(StickyLine{track.id, line.text, line.frameBox});
                }
                continue;
            }
            // New observation.
            Track track;
            track.id = nextTrackId_++;
            track.text = line.text;
            track.lastBox = line.frameBox;
            track.lastObservation = observation;
            if (movement) track.movingEvidence = 1;
            tracks_.push_back(track);
            trackUpdated.push_back(true);
            outcome.flow.push_back(StickyLine{track.id, line.text, line.frameBox});
        }
        // Fixed layer controls stay published across observations that did not include their
        // crop (incremental OCR); reestimateViewport() clears them when the geometry changes.
        if (outcome.fixed.empty() && !fixedLayer_.empty()) outcome.fixed = fixedLayer_;
        fixedLayer_ = outcome.fixed;
        return outcome;
    }

    // Exposes a toolbar collapse / usable viewport change; classification survives geometry
    // changes, but stale fixed observations must be re-observed before they are published again.
    void reestimateViewport() {
        fixedLayer_.clear();
    }
};

// ---------------------------------------------------------------------------------------------
// Feature 14 - spatial index and provenance
// ---------------------------------------------------------------------------------------------

struct RasterRecord {
    Id id{};
    Id pane{};
    Id segment{};
    Id revision{};
    bool fixed{};
    std::int64_t docX{};
    std::int64_t docTop{};
    std::int64_t docBottom{};
    int width{};
    int height{};
    std::wstring text;
    std::vector<Word> tokens;  // token boxes relative to (docX, docTop); line = 0
    Box lastFrameBox{};
    Id lastFrame{};
};

struct AnchorDescriptor {
    Id record{};
    std::wstring text;
    std::int64_t docTop{};
    std::int64_t docX{};
    bool boundary{};
};

struct RasterInsertStats {
    int added{};
    int merged{};
    int retired{};
};

// Sorted line records per segment with interval lookup. Repeated rows keep separate IDs because
// merging compares baseline, horizontal position, neighboring geometry and source type within a
// line-height tolerance; compact token boxes are stored relative to their record origin.
class RasterSpatialIndex {
    std::vector<RasterRecord> records_;
    std::map<Id, std::vector<Id>> segmentOrder_;  // segment -> record ids sorted by docTop/docX
    std::vector<AnchorDescriptor> anchors_;
    Id nextId_{1};
    Id revision_{1};
    int lineHeight_{24};
    int mergeSlack_{6};
    std::size_t compactBytes_{};

    struct WorkingWord {
        std::wstring text;
        Box bounds;
    };
    struct GroupedLine {
        std::wstring text;
        Box frameBox{};
        std::vector<WorkingWord> words;
    };
    static std::vector<GroupedLine> groupWords(const std::vector<Word>& input) {
        std::vector<WorkingWord> words;
        for (const auto& word : input)
            if (!word.text.empty() && word.bounds.width > 0 && word.bounds.height > 0)
                words.push_back({word.text, word.bounds});
        std::vector<GroupedLine> lines;
        if (words.empty()) return lines;
        std::vector<double> heights;
        for (const auto& word : words) heights.push_back(word.bounds.height);
        std::sort(heights.begin(), heights.end());
        const double medianHeight = heights[heights.size() / 2];
        const double centreTolerance = std::max(2.0, medianHeight * 0.5);
        std::sort(words.begin(), words.end(), [](const WorkingWord& a, const WorkingWord& b) {
            const double ac = a.bounds.y + a.bounds.height * 0.5;
            const double bc = b.bounds.y + b.bounds.height * 0.5;
            if (ac != bc) return ac < bc;
            return a.bounds.x < b.bounds.x;
        });
        struct TempLine {
            GroupedLine line;
            double centre{};
        };
        std::vector<TempLine> temp;
        for (const auto& word : words) {
            const double centre = word.bounds.y + word.bounds.height * 0.5;
            int best = -1;
            double bestDistance = std::numeric_limits<double>::max();
            for (std::size_t i = 0; i < temp.size(); ++i) {
                const double distance = std::abs(centre - temp[i].centre);
                const double verticalOverlap = std::max(0.0,
                    std::min(word.bounds.y + word.bounds.height,
                             temp[i].line.frameBox.y + temp[i].line.frameBox.height) -
                    std::max(word.bounds.y, temp[i].line.frameBox.y));
                if (distance <= centreTolerance &&
                    (verticalOverlap > 0 || temp[i].line.frameBox.height <= 0) &&
                    distance < bestDistance) {
                    best = int(i);
                    bestDistance = distance;
                }
            }
            if (best < 0) {
                TempLine created;
                created.centre = centre;
                created.line.frameBox = word.bounds;
                created.line.words.push_back(word);
                temp.push_back(std::move(created));
            } else {
                auto& line = temp[best].line;
                line.frameBox = unite(line.frameBox, word.bounds);
                line.words.push_back(word);
                temp[best].centre = ((line.frameBox.y + line.frameBox.height * 0.5) +
                                     centre) * 0.5;
            }
        }
        for (auto& entry : temp) {
            auto& line = entry.line;
            std::sort(line.words.begin(), line.words.end(), [](const WorkingWord& a, const WorkingWord& b) {
                return a.bounds.x < b.bounds.x;
            });
            for (std::size_t i = 0; i < line.words.size(); ++i) {
                if (i) line.text += L' ';
                line.text += line.words[i].text;
            }
            lines.push_back(std::move(line));
        }
        return lines;
    }
    void sortSegment(Id segment) {
        auto& order = segmentOrder_[segment];
        std::sort(order.begin(), order.end(), [&](Id a, Id b) {
            const RasterRecord* ra = record(a);
            const RasterRecord* rb = record(b);
            if (!ra || !rb) return a < b;
            if (ra->docTop != rb->docTop) return ra->docTop < rb->docTop;
            if (ra->docX != rb->docX) return ra->docX < rb->docX;
            return ra->id < rb->id;
        });
    }
    void rebuildAnchors() {
        anchors_.clear();
        for (const auto& [segment, order] : segmentOrder_) {
            if (order.empty()) continue;
            const auto add = [&](Id id, bool boundary) {
                if (const RasterRecord* rec = record(id))
                    anchors_.push_back(AnchorDescriptor{rec->id, rec->text, rec->docTop,
                                                        rec->docX, boundary});
            };
            add(order.front(), true);
            add(order.back(), true);
            // Distinctive neighboring line anchors (different text from immediate neighbors).
            for (std::size_t i = 1; i + 1 < order.size(); ++i) {
                const RasterRecord* prev = record(order[i - 1]);
                const RasterRecord* cur = record(order[i]);
                const RasterRecord* next = record(order[i + 1]);
                if (!prev || !cur || !next) continue;
                if (cur->text != prev->text && cur->text != next->text)
                    anchors_.push_back(AnchorDescriptor{cur->id, cur->text, cur->docTop,
                                                        cur->docX, false});
            }
        }
        std::sort(anchors_.begin(), anchors_.end(), [](const AnchorDescriptor& a, const AnchorDescriptor& b) {
            if (a.docTop != b.docTop) return a.docTop < b.docTop;
            if (a.docX != b.docX) return a.docX < b.docX;
            return a.record < b.record;
        });
    }
    void accountBytes() {
        compactBytes_ = records_.size() * sizeof(RasterRecord);
        for (const auto& rec : records_) {
            compactBytes_ += rec.text.size() * sizeof(wchar_t);
            compactBytes_ += rec.tokens.size() * sizeof(Word);
        }
    }
public:
    RasterSpatialIndex() = default;
    RasterSpatialIndex(int lineHeight, int mergeSlack = 6)
        : lineHeight_(std::max(1, lineHeight)), mergeSlack_(std::max(0, mergeSlack)) {}

    Id revision() const { return revision_; }
    std::size_t size() const { return records_.size(); }
    std::size_t compactBytes() const { return compactBytes_; }
    const std::vector<RasterRecord>& records() const { return records_; }
    const std::vector<AnchorDescriptor>& anchors() const { return anchors_; }
    const RasterRecord* record(Id id) const {
        for (const auto& rec : records_) if (rec.id == id) return &rec;
        return nullptr;
    }
    RasterRecord* record(Id id) {
        for (auto& rec : records_) if (rec.id == id) return &rec;
        return nullptr;
    }
    const std::vector<Id>& segmentOrder(Id segment) const {
        static const std::vector<Id> empty;
        const auto found = segmentOrder_.find(segment);
        return found == segmentOrder_.end() ? empty : found->second;
    }
    std::vector<const RasterRecord*> recordsIntersecting(Id segment,
                                                        std::int64_t begin,
                                                        std::int64_t end) const {
        std::vector<const RasterRecord*> result;
        const auto found = segmentOrder_.find(segment);
        if (found == segmentOrder_.end()) return result;
        const auto& order = found->second;
        const std::int64_t tolerance = std::max(1, lineHeight_ / 4 + mergeSlack_ / 4);
        const std::int64_t queryTop = begin - tolerance;
        const std::int64_t queryBottom = end + tolerance;
        auto it = std::lower_bound(order.begin(), order.end(), queryTop,
                                   [&](Id id, std::int64_t value) {
                                       const RasterRecord* rec = record(id);
                                       return rec && rec->docBottom < value;
                                   });
        for (; it != order.end(); ++it) {
            const RasterRecord* rec = record(*it);
            if (!rec) continue;
            if (rec->docTop > queryBottom) break;
            if (rec->docBottom >= queryTop) result.push_back(rec);
        }
        return result;
    }

    // Obliterates the previous fixed layer and rebuilds it. Fixed records keep their track id so
    // repeated captures remain one searchable control and changed sticky titles replace old text.
    RasterInsertStats replaceFixedLayer(Id pane, Id segment, const std::vector<StickyLine>& lines) {
        RasterInsertStats stats;
        records_.erase(std::remove_if(records_.begin(), records_.end(),
                                      [&](const RasterRecord& rec) {
                                          if (rec.fixed) { ++stats.retired; return true; }
                                          return false;
                                      }),
                       records_.end());
        segmentOrder_.erase(segment);
        for (const auto& line : lines) {
            if (line.frameBox.width <= 0 || line.frameBox.height <= 0) continue;
            RasterRecord rec;
            rec.id = line.trackId ? line.trackId : nextId_++;
            // Track ids share the global id space; keep the allocator above them.
            if (rec.id >= nextId_) nextId_ = rec.id + 1;
            rec.pane = pane;
            rec.segment = segment;
            rec.revision = ++revision_;
            rec.fixed = true;
            rec.docX = static_cast<std::int64_t>(std::llround(line.frameBox.x));
            rec.docTop = static_cast<std::int64_t>(std::llround(line.frameBox.y));
            rec.docBottom = rec.docTop + static_cast<std::int64_t>(std::llround(line.frameBox.height));
            rec.width = static_cast<int>(std::llround(line.frameBox.width));
            rec.height = static_cast<int>(std::llround(line.frameBox.height));
            rec.text = line.text;
            rec.lastFrameBox = line.frameBox;
            rec.tokens = {Word{line.text, Box{0, 0, line.frameBox.width, line.frameBox.height}, 0}};
            records_.push_back(std::move(rec));
            ++stats.added;
        }
        sortSegment(segment);
        rebuildAnchors();
        accountBytes();
        return stats;
    }

    // Retires flow records that turned out to be stationary (sticky candidates inserted before
    // classification). `localTop` is the line's frame top relative to the moving interior.
    int retireStationaryFlow(const std::wstring& text, std::int64_t localTop, int tolerance = 4) {
        int removed = 0;
        records_.erase(std::remove_if(records_.begin(), records_.end(),
                                      [&](const RasterRecord& rec) {
                                          if (rec.fixed) return false;
                                          if (normalize(rec.text) != normalize(text)) return false;
                                          if (rec.fixed) return false;
                                          // For flow records docTop was offset + localTop; the
                                          // caller checks the current offset separately. Here a
                                          // caller passes docTop itself via localTop when it has
                                          // the offset context; retire exact matching frame/record
                                          // positions through retireStationaryFlowAt instead.
                                          return std::abs(rec.docTop - localTop) <= tolerance;
                                      }),
                       records_.end());
        for (auto& [segment, order] : segmentOrder_) {
            const std::size_t before = order.size();
            order.erase(std::remove_if(order.begin(), order.end(), [&](Id id) {
                            return record(id) == nullptr;
                        }), order.end());
            removed += int(before - order.size());
        }
        if (removed > 0) {
            ++revision_;
            rebuildAnchors();
            accountBytes();
        }
        return removed;
    }

    // Retires flow duplicate records created by a stationary line at earlier offsets.
    int retireStationaryFlowAt(const std::wstring& text, std::int64_t localTop,
                               std::int64_t currentOffset, int tolerance = 6) {
        int removed = 0;
        records_.erase(std::remove_if(records_.begin(), records_.end(),
                                      [&](const RasterRecord& rec) {
                                          if (rec.fixed) return false;
                                          if (normalize(rec.text) != normalize(text)) return false;
                                          const std::int64_t recLocal = rec.docTop - currentOffset;
                                          // Earlier duplicate records differ by whole displacements;
                                          // lastFrameBox keeps the stationary local screen position.
                                          return std::abs(recLocal - localTop) <= tolerance ||
                                                 std::abs(rec.lastFrameBox.y - localTop) <= tolerance;
                                      }),
                       records_.end());
        for (auto& [segment, order] : segmentOrder_) {
            const std::size_t before = order.size();
            order.erase(std::remove_if(order.begin(), order.end(), [&](Id id) {
                            return record(id) == nullptr;
                        }), order.end());
            removed += int(before - order.size());
        }
        if (removed > 0) {
            ++revision_;
            rebuildAnchors();
            accountBytes();
        }
        return removed;
    }

    // Inserts recognized frame-local words for one observation. `offset` is the document offset
    // of the moving interior's top row; `insets` crops fixed chrome out of frame coordinates.
    RasterInsertStats insertObservation(Id pane, Id segment, std::int64_t offset,
                                        const PanelInsets& insets, const std::vector<Word>& frameWords,
                                        Id frameId = 0, bool fixed = false) {
        RasterInsertStats stats;
        const auto lines = groupWords(frameWords);
        if (lines.empty()) return stats;
        const std::int64_t tolerance = std::max(1, lineHeight_ / 4 + mergeSlack_ / 4);
        for (const auto& line : lines) {
            RasterRecord candidate;
            candidate.pane = pane;
            candidate.segment = segment;
            candidate.fixed = fixed;
            candidate.docX = static_cast<std::int64_t>(std::llround(line.frameBox.x - insets.left));
            if (fixed) candidate.docTop = static_cast<std::int64_t>(std::llround(line.frameBox.y));
            else candidate.docTop = offset + static_cast<std::int64_t>(std::llround(line.frameBox.y - insets.top));
            candidate.docBottom = candidate.docTop + static_cast<std::int64_t>(std::llround(line.frameBox.height));
            candidate.width = static_cast<int>(std::llround(line.frameBox.width));
            candidate.height = static_cast<int>(std::llround(line.frameBox.height));
            candidate.text = line.text;
            candidate.lastFrameBox = line.frameBox;
            candidate.lastFrame = frameId;
            // Check projected vertical extent + tolerance in the sorted sequence.
            const auto& order = segmentOrder_[segment];
            RasterRecord* best = nullptr;
            double bestDistance = std::numeric_limits<double>::max();
            for (Id id : order) {
                RasterRecord* rec = record(id);
                if (!rec || rec->fixed != fixed) continue;
                if (rec->docTop > candidate.docBottom + tolerance) break;
                if (rec->docBottom < candidate.docTop - tolerance) continue;
                const double recCentre = double(rec->docTop + rec->docBottom) * 0.5;
                const double candCentre = double(candidate.docTop + candidate.docBottom) * 0.5;
                const double baseline = std::abs(recCentre - candCentre);
                if (baseline > std::max(2.0, lineHeight_ * 0.35)) continue;
                if (std::abs(rec->docX - candidate.docX) > std::max(8, lineHeight_)) continue;
                const double left = std::max(rec->docX, candidate.docX);
                const double right = std::min(rec->docX + rec->width, candidate.docX + candidate.width);
                const double overlap = right - left;
                if (overlap <= 0 && std::abs(rec->docX - candidate.docX) > tolerance) continue;
                if (baseline < bestDistance) { best = rec; bestDistance = baseline; }
            }
            if (best) {
                const bool contentChanged = best->text != candidate.text;
                if (contentChanged) best->revision = ++revision_;
                best->text = candidate.text;
                best->lastFrameBox = candidate.lastFrameBox;
                best->lastFrame = candidate.lastFrame;
                // Preserve document origin identity; update extent from fresh observation when it
                // is more precise. Tokens stay relative to the record origin.
                best->width = candidate.width;
                best->height = candidate.height;
                best->tokens.clear();
                const double originX = double(best->docX) + insets.left;
                const double originY = double(best->docTop) - offset + insets.top;
                for (const auto& word : line.words)
                    best->tokens.push_back(Word{word.text,
                        Box{word.bounds.x - originX, word.bounds.y - originY,
                            word.bounds.width, word.bounds.height}, 0});
                ++stats.merged;
                continue;
            }
            candidate.id = nextId_++;
            candidate.revision = ++revision_;
            const double originX = line.frameBox.x;
            const double originY = line.frameBox.y;
            candidate.tokens.clear();
            for (const auto& word : line.words)
                candidate.tokens.push_back(Word{word.text,
                    Box{word.bounds.x - originX, word.bounds.y - originY,
                        word.bounds.width, word.bounds.height}, 0});
            segmentOrder_[segment].push_back(candidate.id);
            records_.push_back(std::move(candidate));
            ++stats.added;
        }
        sortSegment(segment);
        rebuildAnchors();
        accountBytes();
        return stats;
    }

    // Maps a record to its current frame rectangle for a given offset and panel insets.
    std::optional<Box> frameBoxFor(Id id, std::int64_t offset, const PanelInsets& insets) const {
        const RasterRecord* rec = record(id);
        if (!rec) return std::nullopt;
        if (rec->fixed) return rec->lastFrameBox;
        return Box{double(rec->docX + insets.left),
                   double(insets.top + rec->docTop - offset),
                   double(rec->width), double(rec->height)};
    }

    // Maps a normalized query hit's block to its document record geometry (for overlays).
    std::optional<Box> frameBoxForHit(const Hit& hit, std::int64_t offset,
                                      const PanelInsets& insets) const {
        return frameBoxFor(hit.block, offset, insets);
    }

    // Builds document blocks in reading order: fixed layer first (as a pane-level layer), then
    // flow segments in insertion order ordered by document position. Each block keeps its own
    // stable record revision so repeated observations do not create new hit identities.
    std::vector<Block> blocks(Id pane, Id revision = 0) const {
        std::vector<Block> result;
        (void)revision;
        for (const auto& rec : records_) {
            if (!rec.fixed) continue;
            std::vector<Locator> locators;
            locators.push_back(VisualRef{rec.segment, rec.id, rec.docX, rec.docTop,
                                         rec.width, rec.height});
            result.push_back(makeBlock(rec.id, pane, rec.revision, rec.text, std::move(locators)));
        }
        std::vector<Id> segments;
        for (const auto& [segment, order] : segmentOrder_) {
            if (!order.empty()) segments.push_back(segment);
        }
        std::sort(segments.begin(), segments.end());
        for (Id segment : segments) {
            const auto& order = segmentOrder_.at(segment);
            for (Id id : order) {
                const RasterRecord* rec = record(id);
                if (!rec || rec->fixed) continue;
                std::vector<Locator> locators;
                locators.push_back(VisualRef{rec->segment, rec->id, rec->docX, rec->docTop,
                                             rec->width, rec->height});
                result.push_back(makeBlock(rec->id, pane, rec->revision, rec->text,
                                           std::move(locators)));
            }
        }
        return result;
    }
};

// Bounded working set of full-resolution frames. Only a few recent frames are retained; compact
// text/anchor records remain separate so frame memory is bounded as a document grows.
class FrameWorkingSet {
    struct Entry { Id id{}; long long bytes{}; };
    std::deque<Entry> entries_;
    std::size_t maxFrames_{3};
    long long bytes_{};
    long long peakBytes_{};
public:
    explicit FrameWorkingSet(std::size_t maxFrames = 3) : maxFrames_(std::max<std::size_t>(1, maxFrames)) {}
    void add(Id id, long long bytes) {
        if (bytes <= 0) return;
        entries_.push_back({id, bytes});
        bytes_ += bytes;
        while (entries_.size() > maxFrames_) {
            bytes_ -= entries_.front().bytes;
            entries_.pop_front();
        }
        peakBytes_ = std::max(peakBytes_, bytes_);
    }
    bool contains(Id id) const {
        for (const auto& entry : entries_) if (entry.id == id) return true;
        return false;
    }
    void clear() { entries_.clear(); bytes_ = 0; }
    long long bytes() const { return bytes_; }
    long long peakBytes() const { return peakBytes_; }
    std::size_t size() const { return entries_.size(); }
    std::size_t maxFrames() const { return maxFrames_; }
    std::size_t evictionsTracked() const { return 0; }
};

// ---------------------------------------------------------------------------------------------
// Feature 16 - return to the starting position
// ---------------------------------------------------------------------------------------------

struct StartAnchor {
    Id pane{};
    double scrollPercent{-1.0};
    std::wstring lineText;
    std::int64_t lineDocumentTop{};
    std::int64_t lineLocalOffset{};  // line docTop relative to start offset
    std::int64_t offset{};
    std::int64_t lineX{};
    std::vector<std::wstring> neighbors;
    int lineHeight{16};
};

// Captures a distinctive visible flow line plus a small neighborhood descriptor before scanning.
inline StartAnchor captureStartAnchor(Id pane, std::int64_t offset, int movingHeight,
                                      const RasterSpatialIndex& index, int insetsTop,
                                      int lineHeight, double scrollPercent = -1.0) {
    StartAnchor anchor;
    anchor.pane = pane;
    anchor.scrollPercent = scrollPercent;
    anchor.offset = offset;
    anchor.lineHeight = lineHeight;
    // Ask for records intersecting the visible extent; prefer a line with distinctive neighbors.
    std::vector<const RasterRecord*> candidates;
    for (const auto& rec : index.records()) {
        if (rec.fixed) continue;
        if (rec.docBottom <= offset || rec.docTop >= offset + movingHeight) continue;
        candidates.push_back(&rec);
    }
    std::sort(candidates.begin(), candidates.end(), [](const RasterRecord* a, const RasterRecord* b) {
        if (a->docTop != b->docTop) return a->docTop < b->docTop;
        return a->docX < b->docX;
    });
    if (candidates.empty()) return anchor;
    // Prefer the first line that has distinct text from its immediate neighbors; otherwise first.
    const RasterRecord* chosen = candidates.front();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto* prev = i > 0 ? candidates[i - 1] : nullptr;
        const auto* next = i + 1 < candidates.size() ? candidates[i + 1] : nullptr;
        const bool distinctPrev = !prev || prev->text != candidates[i]->text;
        const bool distinctNext = !next || next->text != candidates[i]->text;
        if (distinctPrev && distinctNext) { chosen = candidates[i]; break; }
    }
    anchor.lineText = chosen->text;
    anchor.lineDocumentTop = chosen->docTop;
    anchor.lineX = chosen->docX;
    anchor.lineLocalOffset = chosen->docTop - offset;
    // Neighbor descriptor: up to two lines before and two after in reading order.
    std::vector<const RasterRecord*> sorted = candidates;
    std::sort(sorted.begin(), sorted.end(), [](const RasterRecord* a, const RasterRecord* b) {
        if (a->docTop != b->docTop) return a->docTop < b->docTop;
        return a->docX < b->docX;
    });
    auto position = std::find(sorted.begin(), sorted.end(), chosen);
    if (position != sorted.end()) {
        const auto indexOf = std::size_t(position - sorted.begin());
        for (int delta = -2; delta <= 2; ++delta) {
            if (delta == 0) continue;
            const auto at = static_cast<std::ptrdiff_t>(indexOf) + delta;
            if (at < 0 || at >= static_cast<std::ptrdiff_t>(sorted.size())) continue;
            anchor.neighbors.push_back(sorted[std::size_t(at)]->text);
        }
    }
    (void)insetsTop;
    return anchor;
}

struct ReturnPlan {
    bool manifestLost{};         // exact anchor line no longer exists
    bool exact{};
    bool tryDirectScroll{};
    double scrollPercent{-1.0};
    std::int64_t targetOffset{};
    std::int64_t expectedAfterDirect{};
    std::int64_t residualCorrection{};
    std::wstring message;
};

// Resolves the saved anchor against the current index. Content inserted above the origin moves
// the anchor's document position; the offset is corrected so it returns to its original local
// placement. Scroll percentages are used only as a coarse first move because they drift when
// content is inserted.
inline ReturnPlan resolveReturn(const StartAnchor& anchor, const RasterSpatialIndex& index,
                                std::int64_t currentOffset, int movingHeight,
                                std::int64_t maxOffset = -1) {
    ReturnPlan plan;
    if (anchor.lineText.empty()) {
        plan.manifestLost = true;
        plan.targetOffset = std::clamp<std::int64_t>(anchor.offset, 0,
            maxOffset >= 0 ? maxOffset : std::numeric_limits<std::int64_t>::max());
        plan.message = L"No starting anchor was recorded";
        return plan;
    }
    const std::wstring wanted = normalize(anchor.lineText);
    std::vector<const RasterRecord*> matches;
    for (const auto& rec : index.records()) {
        if (rec.fixed) continue;
        if (normalize(rec.text) != wanted) continue;
        matches.push_back(&rec);
    }
    // Neighbor descriptor disambiguates repeated labels when available.
    if (matches.size() > 1 && !anchor.neighbors.empty()) {
        std::vector<const RasterRecord*> narrowed;
        const auto& records = index.records();
        for (const RasterRecord* rec : matches) {
            // Look for neighboring records at the same x, immediately above/below.
            std::vector<const RasterRecord*> around;
            for (const auto& other : records) {
                if (other.fixed || other.id == rec->id) continue;
                if (std::abs(other.docX - rec->docX) > std::max(8, anchor.lineHeight)) continue;
                if (other.docBottom <= rec->docTop && rec->docTop - other.docBottom <= anchor.lineHeight * 2)
                    around.push_back(&other);
                else if (other.docTop >= rec->docBottom && other.docTop - rec->docBottom <= anchor.lineHeight * 2)
                    around.push_back(&other);
            }
            bool allFound = true;
            for (const auto& neighbor : anchor.neighbors) {
                const auto found = std::find_if(around.begin(), around.end(), [&](const RasterRecord* other) {
                    return normalize(other->text) == normalize(neighbor);
                });
                if (found == around.end()) { allFound = false; break; }
            }
            if (allFound) narrowed.push_back(rec);
        }
        if (!narrowed.empty()) matches = std::move(narrowed);
    }
    const auto clampOffset = [&](std::int64_t value) {
        std::int64_t result = std::max<std::int64_t>(0, value);
        if (maxOffset >= 0) result = std::min(result, maxOffset);
        return result;
    };
    if (matches.size() == 1) {
        const RasterRecord* rec = matches.front();
        plan.exact = true;
        plan.targetOffset = clampOffset(rec->docTop - anchor.lineLocalOffset);
        plan.expectedAfterDirect = plan.targetOffset;
        plan.tryDirectScroll = anchor.scrollPercent >= 0.0;
        plan.scrollPercent = anchor.scrollPercent;
        plan.residualCorrection = plan.targetOffset - currentOffset;
        plan.message = L"anchor reacquired; returning to the original line";
        return plan;
    }
    if (matches.size() > 1) {
        plan.exact = false;
        plan.manifestLost = false;
        plan.targetOffset = clampOffset(anchor.offset);
        plan.message = L"anchor line is ambiguous; returning to the closest confirmed offset";
        return plan;
    }
    // Original line disappeared: explain exact recovery failed and offer the closest confirmed
    // location (nearest known record vertically to the original document position).
    plan.exact = false;
    plan.manifestLost = true;
    const RasterRecord* closest = nullptr;
    std::int64_t bestDistance = std::numeric_limits<std::int64_t>::max();
    for (const auto& rec : index.records()) {
        if (rec.fixed) continue;
        const std::int64_t distance = std::abs(rec.docTop - anchor.lineDocumentTop);
        if (distance < bestDistance) { bestDistance = distance; closest = &rec; }
    }
    if (closest) plan.targetOffset = clampOffset(closest->docTop - anchor.lineLocalOffset);
    else plan.targetOffset = clampOffset(anchor.offset);
    plan.tryDirectScroll = false;
    plan.residualCorrection = plan.targetOffset - currentOffset;
    plan.message = L"original line no longer exists; closest confirmed location offered";
    (void)movingHeight;
    return plan;
}

// ---------------------------------------------------------------------------------------------
// Feature 17 - revisit a visual match
// ---------------------------------------------------------------------------------------------

enum class RevisitKind { Reached, Step, CoarseJump, Ambiguous, Failed };

struct RevisitDecision {
    RevisitKind kind{RevisitKind::Reached};
    SearchDirection direction{SearchDirection::Down};
    int step{};
    std::int64_t targetOffset{};
    std::wstring message;
};

struct RevisitContext {
    int movingHeight{800};
    int preferredLocal{80};    // desired doc-local top for the target row
    int lineHeight{16};
    int minStep{16};
    int maxStep{0};            // 0 -> movingHeight
    int maxRetries{8};
    bool allowCoarseJump{};
    std::int64_t minOffset{0};
    std::int64_t maxOffset{-1};  // -1 -> unbounded
    bool duplicatesIndistinguishable{};
};

struct RevisitState {
    Id targetBlock{};
    std::int64_t targetTop{};
    RevisitContext context;
    int retries{};
    int signChanges{};
    int lastSign{};
    bool coarseTried{};
    int previousRequestedStep{};
    double observedRatio{1.0};
    bool haveRatio{};
    std::int64_t lastDesired{};
    std::wstring message;
};

inline std::int64_t desiredRevisitOffset(const RevisitState& state) {
    std::int64_t desired = state.targetTop - state.context.preferredLocal;
    desired = std::max(desired, state.context.minOffset);
    if (state.context.maxOffset >= 0) desired = std::min(desired, state.context.maxOffset);
    return desired;
}

inline void startRevisit(RevisitState& state, Id block, std::int64_t targetTop,
                         const RevisitContext& context) {
    state = {};
    state.targetBlock = block;
    state.targetTop = targetTop;
    state.context = context;
    state.context.lineHeight = std::max(1, context.lineHeight);
    state.context.movingHeight = std::max(1, context.movingHeight);
    state.context.minStep = std::max(1, context.minStep);
    if (state.context.maxStep <= 0) state.context.maxStep = state.context.movingHeight;
    state.context.maxStep = std::max(state.context.maxStep, state.context.minStep);
    state.context.maxRetries = std::max(0, state.context.maxRetries);
    state.lastDesired = desiredRevisitOffset(state);
}

// Requests the next bounded revisit movement from the current verified offset.
inline RevisitDecision nextRevisitStep(RevisitState& state, std::int64_t currentOffset) {
    RevisitDecision decision;
    if (state.context.duplicatesIndistinguishable) {
        decision.kind = RevisitKind::Ambiguous;
        decision.message = L"duplicated labels are indistinguishable; refusing to highlight an arbitrary row";
        state.message = decision.message;
        return decision;
    }
    const std::int64_t desired = desiredRevisitOffset(state);
    state.lastDesired = desired;
    const std::int64_t error = desired - currentOffset;
    if (std::abs(error) <= state.context.lineHeight) {
        decision.kind = RevisitKind::Reached;
        decision.targetOffset = desired;
        decision.message = L"target row is within one line height; verify a padded local region";
        state.message = decision.message;
        return decision;
    }
    if (state.signChanges >= 2) {
        decision.kind = RevisitKind::Failed;
        decision.message = L"revisit error changed sign repeatedly; reacquire against a larger region";
        state.message = decision.message;
        return decision;
    }
    if (state.retries >= state.context.maxRetries) {
        decision.kind = RevisitKind::Failed;
        decision.message = L"revisit retry cap reached";
        state.message = decision.message;
        return decision;
    }
    const int sign = error > 0 ? 1 : -1;
    if (state.lastSign != 0 && sign != state.lastSign) {
        ++state.signChanges;
        if (state.signChanges >= 2) {
            decision.kind = RevisitKind::Failed;
            decision.message = L"revisit error changed sign repeatedly; reacquire against a larger region";
            state.message = decision.message;
            return decision;
        }
    }
    state.lastSign = sign;
    if (state.context.allowCoarseJump && !state.coarseTried) {
        state.coarseTried = true;
        decision.kind = RevisitKind::CoarseJump;
        decision.direction = error > 0 ? SearchDirection::Down : SearchDirection::Up;
        decision.targetOffset = desired;
        decision.step = int(std::abs(error));
        decision.message = L"coarse jump using absolute scroll range";
        state.message = decision.message;
        return decision;
    }
    double wanted = double(std::abs(error));
    if (state.haveRatio && state.observedRatio > 0.05)
        wanted = double(std::abs(error)) / state.observedRatio;
    // Reduce the requested step as the remaining error shrinks / requested step shrinks.
    int step = static_cast<int>(std::lround(wanted));
    if (state.previousRequestedStep > 0 && step > state.previousRequestedStep &&
        std::abs(error) < std::abs(desired - currentOffset) + state.context.lineHeight)
        step = std::min(step, state.previousRequestedStep);
    step = std::clamp(step, state.context.minStep, state.context.maxStep);
    state.previousRequestedStep = step;
    decision.kind = RevisitKind::Step;
    decision.direction = error > 0 ? SearchDirection::Down : SearchDirection::Up;
    decision.step = step;
    decision.targetOffset = currentOffset + (error > 0 ? step : -step);
    decision.message = L"bounded relative revisit movement";
    state.message = decision.message;
    return decision;
}

// Reports the measured displacement of the last requested revisit move. Updates the observed
// scroll-increment ratio so a changed scroll increment is compensated, and tracks sign changes.
inline void observeRevisitMove(RevisitState& state, std::int64_t beforeOffset,
                               std::int64_t afterOffset, int requestedStep) {
    ++state.retries;
    const std::int64_t actual = afterOffset - beforeOffset;
    if (requestedStep > 0) {
        const double ratio = std::abs(double(actual)) / double(requestedStep);
        if (ratio > 0.05 && ratio < 20.0) {
            state.observedRatio = state.haveRatio ? (state.observedRatio * 0.5 + ratio * 0.5) : ratio;
            state.haveRatio = true;
        }
    }
    const std::int64_t desired = desiredRevisitOffset(state);
    const int newSign = desired - afterOffset > 0 ? 1 : (desired - afterOffset < 0 ? -1 : 0);
    if (state.lastSign != 0 && newSign != 0 && newSign != state.lastSign) {
        ++state.signChanges;
        state.lastSign = newSign;
    } else if (newSign != 0) {
        state.lastSign = newSign;
    }
}

// ---------------------------------------------------------------------------------------------
// Feature 15/18 helpers: boundary evidence for pixel-only scans
// ---------------------------------------------------------------------------------------------

// Builds the next stable sample's boundary evidence. With a known finite content extent provider
// boundaries are proven when the visible extent touches 0 / contentHeight; otherwise left unknown
// (stationary captures still justify a partial NoMovement stop, never completeness).
inline void applyPixelBoundaries(StableSample& sample, std::int64_t contentHeight) {
    if (contentHeight <= 0) return;
    sample.visibleEnd = std::min(sample.visibleEnd, contentHeight);
    if (sample.visibleBegin <= 0) sample.providerTopBoundary = 0;
    if (sample.visibleEnd >= contentHeight) sample.providerBottomBoundary = contentHeight;
}

}  // namespace vf
