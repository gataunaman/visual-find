#pragma once
#include "document.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Feature 30: markers along a scroll range.
// Marker placement, destination scroll offsets and clustering are separate calculations.
namespace vf {

// Full content extent in document coordinates. `reliable` must be true and `height` positive
// before any global track position is produced; a capture count can never stand in for it.
struct ContentExtent {
    bool reliable{};
    double origin{};  // document y of the content top; may be nonzero
    double height{};  // H, full content height
    bool operator==(const ContentExtent&) const = default;
};

// Marker position on a track of height T: T * clamp((y - origin) / H, 0, 1).
// Depends only on the content extent and the track height, never on the viewport.
inline std::optional<double> markerPosition(double centerY, double trackHeight,
                                            const ContentExtent& extent) {
    if (!extent.reliable || !(extent.height > 0.0) || !(trackHeight > 0.0) ||
        !std::isfinite(centerY))
        return std::nullopt;
    const double fraction = std::clamp((centerY - extent.origin) / extent.height, 0.0, 1.0);
    return trackHeight * fraction;
}

// Preferred vertical placement of the destination line within the viewport, as a fraction of
// the viewport height measured from its top (0 = top, 0.5 = center, 1 = bottom).
struct ScrollPlacement {
    double viewportHeight{};
    double preferredFraction{1.0 / 3.0};
};

// Destination scroll offset for a line at `centerY`. Depends on the viewport height and the
// preferred placement, and stays clamped to the reliable content extent.
inline std::optional<double> destinationScrollOffset(double centerY, const ContentExtent& extent,
                                                     const ScrollPlacement& placement) {
    if (!extent.reliable || !(extent.height > 0.0) || !(placement.viewportHeight >= 0.0) ||
        !std::isfinite(centerY))
        return std::nullopt;
    const double fraction = std::clamp(placement.preferredFraction, 0.0, 1.0);
    const double maxOffset =
        extent.origin + std::max(0.0, extent.height - placement.viewportHeight);
    const double wanted = centerY - placement.viewportHeight * fraction;
    return std::clamp(wanted, extent.origin, maxOffset);
}

enum class MarkerPresentation {
    SingleTrack,     // one segment with a reliable extent: positions along one track
    SegmentedTrack,  // disconnected segments with a reliable extent: separate cluster lists
    GroupedList,     // no reliable extent: grouped hit list, no track positions at all
};

struct MarkerHit {
    Id id{};           // hit identity
    Id segment{};      // segment identity; 0 means an unspecified/single segment
    double centerY{};  // document coordinate of the match center
};

struct MarkerCluster {
    std::optional<double> position;  // track pixels; nullopt when no reliable extent exists
    double centerY{};                // representative center (first hit in the cluster)
    std::size_t count{};
    std::vector<Id> hits;
    std::vector<std::size_t> indices;  // indices into the input hit list
};

struct MarkerGroup {
    Id segment{};
    bool positioned{};
    double trackHeight{};
    std::vector<MarkerCluster> clusters;
};

struct MarkerTrack {
    MarkerPresentation presentation{MarkerPresentation::GroupedList};
    bool extentReliable{};
    std::vector<MarkerGroup> groups;
    std::size_t totalHits{};

    std::size_t clusterCount() const {
        std::size_t count = 0;
        for (const auto& group : groups) count += group.clusters.size();
        return count;
    }
};

// Builds the marker presentation. Nearby markers (within `clusterPixels` of the cluster anchor
// position) are merged and their count exposed. Disconnected segments never cluster together.
inline MarkerTrack buildMarkerTrack(const std::vector<MarkerHit>& hits, double trackHeight,
                                    const ContentExtent& extent, double clusterPixels = 1.0) {
    MarkerTrack track;
    track.totalHits = hits.size();
    const bool positionsAvailable =
        extent.reliable && extent.height > 0.0 && trackHeight > 0.0;

    // Segment groups in order of first appearance so reading order is preserved.
    std::vector<Id> segmentOrder;
    for (const auto& hit : hits) {
        if (std::find(segmentOrder.begin(), segmentOrder.end(), hit.segment) == segmentOrder.end())
            segmentOrder.push_back(hit.segment);
    }
    if (segmentOrder.empty()) segmentOrder.push_back(0);

    if (segmentOrder.size() > 1)
        track.presentation =
            positionsAvailable ? MarkerPresentation::SegmentedTrack : MarkerPresentation::GroupedList;
    else
        track.presentation =
            positionsAvailable ? MarkerPresentation::SingleTrack : MarkerPresentation::GroupedList;
    track.extentReliable = extent.reliable;

    for (Id segment : segmentOrder) {
        MarkerGroup group;
        group.segment = segment;
        group.positioned = positionsAvailable;
        group.trackHeight = trackHeight;

        struct Entry {
            std::size_t index{};
            double sortY{};
            std::optional<double> position;
        };
        std::vector<Entry> entries;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].segment != segment) continue;
            Entry entry;
            entry.index = i;
            entry.sortY = hits[i].centerY;
            if (positionsAvailable)
                entry.position = markerPosition(hits[i].centerY, trackHeight, extent);
            entries.push_back(entry);
        }
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            if (a.position && b.position) {
                if (*a.position != *b.position) return *a.position < *b.position;
            }
            return a.sortY < b.sortY;
        });

        if (positionsAvailable) {
            bool haveCluster = false;
            double anchor = 0.0;
            for (const auto& entry : entries) {
                if (!entry.position) {
                    // A non-finite center cannot be placed on the track; expose it as its own
                    // unpositioned cluster instead of guessing a coordinate.
                    MarkerCluster cluster;
                    cluster.centerY = entry.sortY;
                    cluster.count = 1;
                    cluster.hits.push_back(hits[entry.index].id);
                    cluster.indices.push_back(entry.index);
                    group.clusters.push_back(std::move(cluster));
                    continue;
                }
                if (!haveCluster || *entry.position - anchor > clusterPixels) {
                    MarkerCluster cluster;
                    cluster.position = *entry.position;
                    cluster.centerY = entry.sortY;
                    cluster.count = 1;
                    cluster.hits.push_back(hits[entry.index].id);
                    cluster.indices.push_back(entry.index);
                    group.clusters.push_back(std::move(cluster));
                    anchor = *entry.position;
                    haveCluster = true;
                } else {
                    MarkerCluster& cluster = group.clusters.back();
                    cluster.count += 1;
                    cluster.hits.push_back(hits[entry.index].id);
                    cluster.indices.push_back(entry.index);
                }
            }
        } else {
            // No reliable extent: keep a grouped list ordered by known document y (if any) with
            // no track positions and no percentage derived from the number of captures.
            for (const auto& entry : entries) {
                MarkerCluster cluster;
                cluster.centerY = entry.sortY;
                cluster.count = 1;
                cluster.hits.push_back(hits[entry.index].id);
                cluster.indices.push_back(entry.index);
                group.clusters.push_back(std::move(cluster));
            }
        }
        track.groups.push_back(std::move(group));
    }
    return track;
}

// Destination scroll offset for a selected marker cluster. Only available when the full extent
// is reliable; the offset is independent of the marker's track position.
inline std::optional<double> selectedDestinationScrollOffset(const MarkerTrack& track,
                                                             std::size_t groupIndex,
                                                             std::size_t clusterIndex,
                                                             const ContentExtent& extent,
                                                             const ScrollPlacement& placement) {
    if (groupIndex >= track.groups.size()) return std::nullopt;
    const MarkerGroup& group = track.groups[groupIndex];
    if (clusterIndex >= group.clusters.size()) return std::nullopt;
    return destinationScrollOffset(group.clusters[clusterIndex].centerY, extent, placement);
}

}  // namespace vf
