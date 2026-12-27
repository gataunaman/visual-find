#pragma once
#include "alignment.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace vf {

// ---------------------------------------------------------------------------------------------
// Change detection beyond scrolling (PLANS.md 21)
// ---------------------------------------------------------------------------------------------

enum class ChangeNotificationSource { ProviderText, ProviderStructure, Geometry, VisualSample };

struct OverlayRects {
    std::vector<PanelArea> rects;  // search bar, highlights; excluded from visual evidence
};

enum class ChangeCheckKind {
    None,
    ContentChange,
    CaretOnly,
    NoiseOnly,
    CleanSampleOnly,
    GeometryRebaseline,
};

struct ChangePolicy {
    int tileSize{64};                 // physical-pixel comparison tile
    int pixelDelta{16};               // luminance difference that counts as a changed pixel
    int minTileChangedPixels{8};      // per-tile changed pixels to call a tile changed
    int contrastThreshold{24};        // localized luminance contrast a changed tile must reach
    int caretMaxWidth{3};             // a changed region this narrow is a caret, never a refresh
    std::int64_t coalesceDelayMs{40}; // notifications schedule one check after this delay
    std::int64_t maxUpdateDelayMs{60};
    std::int64_t visualSampleIntervalMs{250};  // low-rate visual sampling floor
};

struct ChangeCheckResult {
    bool ran{};
    ChangeCheckKind kind{ChangeCheckKind::None};
    bool refresh{false};
    bool caretOnly{false};
    bool noiseOnly{false};
    bool geometryChanged{false};
    bool cleanSampleRequired{false};
    bool occludedTreatedAsDeleted{false};
    int cleanSampleTiles{};
    int changedTiles{};
    int significantTiles{};
    int comparedTiles{};
    int occludedTiles{};
    long long changedPixels{};
    long long comparedPixels{};
    double changedFraction{};
    double meanDiff{};
    double maxLocalizedContrast{};
    long long changedBoundingWidth{};
    long long changedBoundingHeight{};
    std::int64_t updateDelayMs{};
    int coalescedNotifications{};
    std::vector<PanelArea> readRegions;  // clean tiles to index / re-read
};

namespace change_detect_detail {
inline unsigned char lumaAt(const unsigned char* pixel) {
    return static_cast<unsigned char>((unsigned(pixel[2]) * 77u + unsigned(pixel[1]) * 150u +
                                       unsigned(pixel[0]) * 29u) >> 8);
}
inline bool contains(const PanelArea& rect, int x, int y) {
    return x >= rect.x && y >= rect.y && x < rect.x + rect.width && y < rect.y + rect.height;
}
inline bool intersects(const PanelArea& a, const PanelArea& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height &&
           b.y < a.y + a.height;
}
inline bool sameArea(const PanelArea& a, const PanelArea& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
}  // namespace change_detect_detail

// Combines provider notifications, geometry events and low-rate visual samples. Notifications
// schedule a coalesced check; bursts become one comparison of the active pane in 64x64 physical
// pixel tiles measuring changed area and localized contrast. The active pane only is compared,
// overlays (search bar, highlights) are excluded, and occluded pixels are never treated as
// deleted: when an overlay uncovers an area a clean sample is required and read instead.
class ChangeDetector {
    ChangePolicy policy_{};
    bool searchActive_{false};
    std::uint64_t pane_{};
    PanelArea paneRect_{};
    bool paneSet_{false};
    bool geometryDirty_{false};

    std::vector<unsigned char> baseline_;  // last known clean BGRA pixels
    int frameWidth_{}, frameHeight_{};
    std::vector<unsigned char> occludedMask_;  // 1 where the last processed capture was occluded

    bool pending_{false};
    std::int64_t firstPendingMs_{};
    std::int64_t dueMs_{};
    int pendingCount_{};
    std::int64_t lastVisualNotifyMs_{-1LL << 60};

    std::uint64_t scheduledChecks_{};
    std::uint64_t coalescedNotifications_{};
    std::uint64_t ignoredNotifications_{};
    std::uint64_t throttledVisualSamples_{};
    std::uint64_t checks_{};
    std::uint64_t refreshes_{};

    int tileSize() const { return std::max(1, policy_.tileSize); }
    int tilesX() const { return (paneRect_.width + tileSize() - 1) / tileSize(); }
    int tilesY() const { return (paneRect_.height + tileSize() - 1) / tileSize(); }
    PanelArea tileRect(int tx, int ty) const {
        const int x0 = paneRect_.x + tx * tileSize();
        const int y0 = paneRect_.y + ty * tileSize();
        const int x1 = std::min(paneRect_.x + paneRect_.width, x0 + tileSize());
        const int y1 = std::min(paneRect_.y + paneRect_.height, y0 + tileSize());
        return PanelArea{x0, y0, x1 - x0, y1 - y0};
    }
    static bool coveredBy(const std::vector<PanelArea>& rects, int x, int y) {
        for (const auto& rect : rects)
            if (change_detect_detail::contains(rect, x, y)) return true;
        return false;
    }
    bool tileHasOverlay(const PanelArea& tile, const OverlayRects& overlays) const {
        for (const auto& rect : overlays.rects)
            if (change_detect_detail::intersects(tile, rect)) return true;
        return false;
    }

    void copyFrame(const FrameBuffer& frame, int stride) {
        frameWidth_ = frame.width;
        frameHeight_ = frame.height;
        baseline_.assign(static_cast<std::size_t>(frame.width) * frame.height * 4, 0);
        for (int y = 0; y < frame.height; ++y) {
            const unsigned char* row = frame.pixels + static_cast<std::size_t>(y) * stride;
            std::copy(row, row + static_cast<std::size_t>(frame.width) * 4,
                      baseline_.begin() + static_cast<std::size_t>(y) * frame.width * 4);
        }
        occludedMask_.assign(static_cast<std::size_t>(frame.width) * frame.height, 0);
    }
    void rebuildOcclusionMask(const OverlayRects& overlays) {
        if (static_cast<int>(occludedMask_.size()) != frameWidth_ * frameHeight_) return;
        for (int y = 0; y < frameHeight_; ++y)
            for (int x = 0; x < frameWidth_; ++x)
                occludedMask_[static_cast<std::size_t>(y) * frameWidth_ + x] =
                    coveredBy(overlays.rects, x, y) ? 1 : 0;
    }

    std::vector<PanelArea> cleanTiles(const OverlayRects& overlays) const {
        std::vector<PanelArea> regions;
        for (int ty = 0; ty < tilesY(); ++ty) {
            for (int tx = 0; tx < tilesX(); ++tx) {
                const PanelArea tile = tileRect(tx, ty);
                if (tileHasOverlay(tile, overlays)) continue;
                regions.push_back(tile);
            }
        }
        return regions;
    }

    bool schedule(ChangeNotificationSource source, std::int64_t timeMs) {
        if (!searchActive_) {
            ++ignoredNotifications_;
            return false;
        }
        if (source == ChangeNotificationSource::VisualSample) {
            if (timeMs - lastVisualNotifyMs_ < policy_.visualSampleIntervalMs) {
                ++throttledVisualSamples_;
                return false;
            }
            lastVisualNotifyMs_ = timeMs;
        }
        if (!pending_) {
            pending_ = true;
            firstPendingMs_ = timeMs;
            dueMs_ = timeMs + policy_.coalesceDelayMs;
            pendingCount_ = 1;
            ++scheduledChecks_;
        } else {
            ++pendingCount_;
            ++coalescedNotifications_;
        }
        return true;
    }

    ChangeCheckResult runCheck(const FrameBuffer& frame, const OverlayRects& overlays,
                               std::int64_t nowMs, std::int64_t delayMs, int coalesced) {
        (void)nowMs;
        ChangeCheckResult result;
        result.ran = true;
        result.updateDelayMs = delayMs;
        result.coalescedNotifications = coalesced;
        ++checks_;

        const int stride = frame.stride > 0 ? frame.stride : frame.width * 4;
        const bool validFrame = frame.pixels && frame.width > 0 && frame.height > 0 &&
                                stride >= frame.width * 4;
        const bool validPane = paneSet_ && validFrame && paneRect_.width > 0 &&
                               paneRect_.height > 0 && paneRect_.x >= 0 && paneRect_.y >= 0 &&
                               paneRect_.x + paneRect_.width <= frame.width &&
                               paneRect_.y + paneRect_.height <= frame.height;
        if (!validFrame || !validPane) {
            // Keep the pending state consumed; nothing is compared without a valid pane.
            result.coalescedNotifications = coalesced;
            return result;
        }

        const bool hadBaseline = !baseline_.empty() && frameWidth_ > 0 && frameHeight_ > 0;
        const bool geometryChange = hadBaseline &&
                                    (geometryDirty_ || frameWidth_ != frame.width ||
                                     frameHeight_ != frame.height);
        if (!hadBaseline || geometryChange) {
            const bool geometryEvent = geometryChange;
            copyFrame(frame, stride);
            rebuildOcclusionMask(overlays);
            geometryDirty_ = false;
            result.geometryChanged = geometryEvent;
            result.kind = geometryEvent ? ChangeCheckKind::GeometryRebaseline
                                        : ChangeCheckKind::None;
            result.readRegions = cleanTiles(overlays);
            int occluded = 0;
            for (int ty = 0; ty < tilesY(); ++ty)
                for (int tx = 0; tx < tilesX(); ++tx)
                    if (tileHasOverlay(tileRect(tx, ty), overlays)) ++occluded;
            result.occludedTiles = occluded;
            result.cleanSampleTiles = 0;
            result.cleanSampleRequired = false;
            result.refresh = false;
            result.occludedTreatedAsDeleted = false;
            return result;
        }

        struct TileStat {
            int currentOccludedPixels{};
            int cleanSamplePixels{};
            int changedPixels{};
            int maxDiff{};
            int comparedPixels{};
        };
        const int txCount = tilesX(), tyCount = tilesY();
        std::vector<TileStat> stats(static_cast<std::size_t>(txCount) * tyCount);
        std::vector<unsigned char> newMask(static_cast<std::size_t>(frameWidth_) * frameHeight_, 0);

        long long sumDiff = 0;
        long long changedPixels = 0;
        long long comparedPixels = 0;
        bool haveChanged = false;
        int minX = 0, maxX = 0, minY = 0, maxY = 0;
        const int ts = tileSize();

        for (int y = paneRect_.y; y < paneRect_.y + paneRect_.height; ++y) {
            const int ty = (y - paneRect_.y) / ts;
            for (int x = paneRect_.x; x < paneRect_.x + paneRect_.width; ++x) {
                const int tx = (x - paneRect_.x) / ts;
                TileStat& tile = stats[static_cast<std::size_t>(ty) * txCount + tx];
                const std::size_t pixelIndex =
                    static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) * 4;
                const std::size_t maskIndex =
                    static_cast<std::size_t>(y) * frameWidth_ + x;
                const bool currentOccluded = coveredBy(overlays.rects, x, y);
                const bool previousOccluded = occludedMask_[maskIndex] != 0;
                if (currentOccluded) {
                    newMask[maskIndex] = 1;  // keep baseline's last clean pixel underneath
                    ++tile.currentOccludedPixels;
                    continue;
                }
                newMask[maskIndex] = 0;
                if (previousOccluded) {
                    // Newly uncovered: obtain a clean sample, never count hidden content as
                    // deleted and never diff stale pixels against overlay pixels.
                    ++tile.cleanSamplePixels;
                    std::copy(frame.pixels + pixelIndex, frame.pixels + pixelIndex + 4,
                              baseline_.begin() + pixelIndex);
                    continue;
                }
                ++tile.comparedPixels;
                ++comparedPixels;
                const int diff = std::abs(
                    int(change_detect_detail::lumaAt(baseline_.data() + pixelIndex)) -
                    int(change_detect_detail::lumaAt(frame.pixels + pixelIndex)));
                sumDiff += diff;
                if (diff > policy_.pixelDelta) {
                    ++tile.changedPixels;
                    tile.maxDiff = std::max(tile.maxDiff, diff);
                    ++changedPixels;
                    if (!haveChanged) {
                        minX = maxX = x;
                        minY = maxY = y;
                        haveChanged = true;
                    } else {
                        minX = std::min(minX, x);
                        maxX = std::max(maxX, x);
                        minY = std::min(minY, y);
                        maxY = std::max(maxY, y);
                    }
                }
                std::copy(frame.pixels + pixelIndex, frame.pixels + pixelIndex + 4,
                          baseline_.begin() + pixelIndex);
            }
        }
        occludedMask_.swap(newMask);

        int occludedTiles = 0, comparedTileCount = 0, changedTiles = 0, significantTiles = 0;
        int cleanSampleTiles = 0, maxLocalizedContrast = 0;
        std::vector<PanelArea> significantRegions, cleanSampleRegions, readRegions;
        for (int ty = 0; ty < tyCount; ++ty) {
            for (int tx = 0; tx < txCount; ++tx) {
                const TileStat& tile = stats[static_cast<std::size_t>(ty) * txCount + tx];
                const PanelArea rect = tileRect(tx, ty);
                if (tile.currentOccludedPixels > 0) ++occludedTiles;
                if (tile.comparedPixels > 0) ++comparedTileCount;
                if (tile.changedPixels > 0) {
                    ++changedTiles;
                    maxLocalizedContrast = std::max(maxLocalizedContrast, tile.maxDiff);
                }
                if (tile.cleanSamplePixels > 0) {
                    ++cleanSampleTiles;
                    if (!tileHasOverlay(rect, overlays)) cleanSampleRegions.push_back(rect);
                }
                const bool significant = tile.changedPixels >= policy_.minTileChangedPixels &&
                                         tile.maxDiff >= policy_.contrastThreshold;
                if (significant) {
                    ++significantTiles;
                    if (!tileHasOverlay(rect, overlays)) significantRegions.push_back(rect);
                }
            }
        }

        result.changedPixels = changedPixels;
        result.comparedPixels = comparedPixels;
        result.changedTiles = changedTiles;
        result.significantTiles = significantTiles;
        result.comparedTiles = comparedTileCount;
        result.occludedTiles = occludedTiles;
        result.maxLocalizedContrast = double(maxLocalizedContrast);
        result.changedFraction = comparedPixels > 0
                                     ? double(changedPixels) / double(comparedPixels)
                                     : 0.0;
        result.meanDiff = comparedPixels > 0 ? double(sumDiff) / double(comparedPixels) : 0.0;
        result.changedBoundingWidth = haveChanged ? maxX - minX + 1 : 0;
        result.changedBoundingHeight = haveChanged ? maxY - minY + 1 : 0;
        result.cleanSampleTiles = cleanSampleTiles;
        result.cleanSampleRequired = cleanSampleTiles > 0;
        result.occludedTreatedAsDeleted = false;
        result.caretOnly = changedPixels > 0 &&
                           result.changedBoundingWidth <= policy_.caretMaxWidth;
        result.noiseOnly = changedPixels > 0 && significantTiles == 0 && !result.caretOnly;
        result.refresh = significantTiles > 0 && !result.caretOnly;
        if (result.refresh) {
            result.kind = ChangeCheckKind::ContentChange;
            ++refreshes_;
            readRegions = significantRegions;
            readRegions.insert(readRegions.end(), cleanSampleRegions.begin(),
                               cleanSampleRegions.end());
        } else if (changedPixels == 0) {
            result.kind = result.cleanSampleRequired ? ChangeCheckKind::CleanSampleOnly
                                                     : ChangeCheckKind::None;
            readRegions = cleanSampleRegions;
        } else if (result.caretOnly) {
            result.kind = ChangeCheckKind::CaretOnly;
            if (result.cleanSampleRequired) readRegions = cleanSampleRegions;
        } else {
            result.kind = ChangeCheckKind::NoiseOnly;
            if (result.cleanSampleRequired) readRegions = cleanSampleRegions;
        }
        result.readRegions = std::move(readRegions);
        return result;
    }

public:
    ChangeDetector() = default;

    void setPolicy(const ChangePolicy& policy) { policy_ = policy; }
    const ChangePolicy& policy() const { return policy_; }

    void setSearchActive(bool active) { searchActive_ = active; }
    bool searchActive() const { return searchActive_; }

    void setPane(std::uint64_t pane, const PanelArea& rect) {
        if (paneSet_ && (pane != pane_ || !change_detect_detail::sameArea(rect, paneRect_)))
            geometryDirty_ = true;
        pane_ = pane;
        paneRect_ = rect;
        paneSet_ = true;
    }
    std::uint64_t pane() const { return pane_; }
    const PanelArea& paneRect() const { return paneRect_; }

    // A geometry event updates the active pane rectangle; a changed rectangle re-baselines.
    bool notifyGeometry(const PanelArea& rect, std::int64_t timeMs) {
        if (paneSet_ && !change_detect_detail::sameArea(rect, paneRect_)) geometryDirty_ = true;
        paneRect_ = rect;
        paneSet_ = true;
        return schedule(ChangeNotificationSource::Geometry, timeMs);
    }

    bool notify(ChangeNotificationSource source, std::int64_t timeMs) {
        return schedule(source, timeMs);
    }

    bool hasPendingCheck() const { return pending_; }
    std::int64_t dueTime() const { return dueMs_; }
    bool checkDue(std::int64_t nowMs) const { return pending_ && nowMs >= dueMs_; }

    // Establish a known clean baseline (for example the current pane before search started).
    void setBaseline(const FrameBuffer& frame, const OverlayRects& overlays) {
        if (!frame.pixels || frame.width <= 0 || frame.height <= 0) return;
        const int stride = frame.stride > 0 ? frame.stride : frame.width * 4;
        if (stride < frame.width * 4) return;
        copyFrame(frame, stride);
        rebuildOcclusionMask(overlays);
        geometryDirty_ = false;
    }

    std::optional<ChangeCheckResult> poll(const FrameBuffer& frame, const OverlayRects& overlays,
                                          std::int64_t nowMs) {
        if (!pending_ || nowMs < dueMs_) return std::nullopt;
        const int coalesced = std::max(0, pendingCount_ - 1);
        const std::int64_t delay = nowMs - firstPendingMs_;
        pending_ = false;
        pendingCount_ = 0;
        return runCheck(frame, overlays, nowMs, delay, coalesced);
    }

    ChangeCheckResult checkNow(const FrameBuffer& frame, const OverlayRects& overlays,
                               std::int64_t nowMs) {
        int coalesced = 0;
        std::int64_t delay = 0;
        if (pending_) {
            coalesced = std::max(0, pendingCount_ - 1);
            delay = nowMs - firstPendingMs_;
        }
        pending_ = false;
        pendingCount_ = 0;
        return runCheck(frame, overlays, nowMs, delay, coalesced);
    }

    std::vector<PanelArea> cleanReadRegions(const OverlayRects& overlays) const {
        return cleanTiles(overlays);
    }

    // ---- inspection ----
    std::uint64_t scheduledCheckCount() const { return scheduledChecks_; }
    std::uint64_t coalescedNotificationCount() const { return coalescedNotifications_; }
    std::uint64_t ignoredNotificationCount() const { return ignoredNotifications_; }
    std::uint64_t throttledVisualSampleCount() const { return throttledVisualSamples_; }
    std::uint64_t checkCount() const { return checks_; }
    std::uint64_t refreshCount() const { return refreshes_; }
};

}  // namespace vf
