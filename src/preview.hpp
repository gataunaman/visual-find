#pragma once
#include "document.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Feature 29: context previews built lazily for visible result rows.
namespace vf {

namespace preview_detail {

inline bool isWordChar(wchar_t c) {
    if (c == L'_') return true;
    WORD type{};
    return GetStringTypeW(CT_CTYPE1, &c, 1, &type) &&
           (type & (C1_ALPHA | C1_DIGIT)) != 0;
}

inline std::wstring formatPixels(double distance) {
    const long long pixels = static_cast<long long>(std::llround(distance));
    return std::to_wstring(pixels);
}

}  // namespace preview_detail

enum class RelativeLocation { Current, Above, Below, Unknown };

struct ViewportRange {
    double top{};
    double bottom{};
    bool operator==(const ViewportRange&) const = default;
};

// Position of a result relative to the current viewport, not a global document percentage.
struct PreviewLocation {
    RelativeLocation relation{RelativeLocation::Unknown};
    double distance{};  // pixels outside the viewport; 0 when current or unknown
    std::wstring text;
    bool operator==(const PreviewLocation&) const = default;
};

inline PreviewLocation relativeLocation(double centerY, const ViewportRange& viewport,
                                        bool known = true) {
    PreviewLocation info;
    if (!known) {
        info.relation = RelativeLocation::Unknown;
        info.distance = 0.0;
        info.text = L"location unknown";
        return info;
    }
    const double top = std::min(viewport.top, viewport.bottom);
    const double bottom = std::max(viewport.top, viewport.bottom);
    if (centerY < top) {
        info.relation = RelativeLocation::Above;
        info.distance = top - centerY;
        info.text = preview_detail::formatPixels(info.distance) + L" px above current view";
    } else if (centerY > bottom) {
        info.relation = RelativeLocation::Below;
        info.distance = centerY - bottom;
        info.text = preview_detail::formatPixels(info.distance) + L" px below current view";
    } else {
        info.relation = RelativeLocation::Current;
        info.distance = 0.0;
        info.text = L"in current view";
    }
    return info;
}

// A known section heading with a document position. The nearest heading at or above a result
// in the same pane identifies its setting.
struct HeadingRef {
    Id id{};
    Id pane{};
    double y{};
    std::wstring text;
};

inline std::optional<HeadingRef> nearestHeading(const std::vector<HeadingRef>& headings, Id pane,
                                                double y) {
    std::optional<HeadingRef> best;
    for (const auto& heading : headings) {
        if (heading.pane != pane) continue;
        if (heading.y > y) continue;
        if (!best || heading.y >= best->y) best = heading;
    }
    return best;
}

// Excerpt of the original block around a hit, preserving the provider spelling and punctuation.
// The window is trimmed at word boundaries so no displayed edge cuts a word in half.
struct PreviewExcerpt {
    std::wstring text;               // excerpt, with U+2026 ellipses when trimmed
    std::size_t matchBegin{};        // offset of the match inside `text`
    std::size_t matchEnd{};
    bool trimmedStart{};
    bool trimmedEnd{};
};

inline PreviewExcerpt buildExcerpt(const Block& block, const Hit& hit, std::size_t before = 40,
                                   std::size_t after = 40) {
    PreviewExcerpt excerpt;
    const auto span = sourceSpanFor(block, hit.begin, hit.end);
    if (!span) return excerpt;
    const std::wstring& source = block.original;
    const std::size_t matchBegin = std::min<std::size_t>(span->begin, source.size());
    const std::size_t matchEnd = std::min<std::size_t>(span->end, source.size());
    if (matchEnd <= matchBegin) return excerpt;
    std::size_t start = matchBegin > before ? matchBegin - before : 0;
    std::size_t end = std::min(source.size(), matchEnd + after);
    // Drop a partial word at the window edge instead of displaying it cut in half.
    while (start > 0 && start < matchBegin && preview_detail::isWordChar(source[start - 1]) &&
           preview_detail::isWordChar(source[start])) {
        ++start;
    }
    while (end > matchEnd && end < source.size() && preview_detail::isWordChar(source[end - 1]) &&
           preview_detail::isWordChar(source[end])) {
        --end;
    }
    while (start < matchBegin && whitespace(source[start])) ++start;
    while (end > matchEnd && whitespace(source[end - 1])) --end;
    excerpt.trimmedStart = start > 0;
    excerpt.trimmedEnd = end < source.size();
    std::wstring text;
    if (excerpt.trimmedStart) text += L"\u2026";
    const std::size_t matchOffset = text.size() + (matchBegin - start);
    text += source.substr(start, end - start);
    if (excerpt.trimmedEnd) text += L"\u2026";
    excerpt.text = std::move(text);
    excerpt.matchBegin = matchOffset;
    excerpt.matchEnd = matchOffset + (matchEnd - matchBegin);
    return excerpt;
}

// A source image crop is shown only while its observation is current, or when the observation
// was explicitly marked as an earlier one.
struct PreviewCrop {
    Id frame{};
    Id segment{};
    Box bounds;
    bool current{};
    bool earlierObservation{};
    std::wstring caption;
    bool operator==(const PreviewCrop&) const = default;
};

inline std::optional<PreviewCrop> makePreviewCrop(Id currentFrame, Id frame, bool markedEarlier,
                                                  Id segment, Box bounds) {
    if (frame == 0 || bounds.width <= 0.0 || bounds.height <= 0.0) return std::nullopt;
    const bool current = currentFrame != 0 && frame == currentFrame;
    if (!current && !markedEarlier) return std::nullopt;
    PreviewCrop crop;
    crop.frame = frame;
    crop.segment = segment;
    crop.bounds = bounds;
    crop.current = current;
    crop.earlierObservation = !current && markedEarlier;
    crop.caption = current ? L"current observation" : L"earlier observation";
    return crop;
}

struct PreviewInput {
    Block block;
    Hit hit;
    std::wstring paneName;
    double centerY{};
    bool locationKnown{true};
    Id segment{};
    Id frame{};
    Box cropBounds;
    bool earlierObservation{};
    std::size_t before{40};
    std::size_t after{40};
};

struct Preview {
    std::wstring excerpt;
    std::size_t matchBegin{};
    std::size_t matchEnd{};
    std::wstring paneName;
    std::wstring heading;  // nearest known heading; empty when unknown
    PreviewLocation location;
    std::optional<PreviewCrop> crop;
    bool hasHeading() const { return !heading.empty(); }
};

inline Preview buildPreview(const PreviewInput& input, const std::vector<HeadingRef>& headings,
                            const ViewportRange& viewport, Id currentFrame) {
    Preview preview;
    const PreviewExcerpt excerpt = buildExcerpt(input.block, input.hit, input.before, input.after);
    preview.excerpt = excerpt.text;
    preview.matchBegin = excerpt.matchBegin;
    preview.matchEnd = excerpt.matchEnd;
    preview.paneName = input.paneName;
    if (const auto heading = nearestHeading(headings, input.block.pane, input.centerY))
        preview.heading = heading->text;
    preview.location = relativeLocation(input.centerY, viewport, input.locationKnown);
    preview.crop = makePreviewCrop(currentFrame, input.frame, input.earlierObservation,
                                   input.segment, input.cropBounds);
    return preview;
}

// Lazily generates previews only for the visible result rows. Scrolling back reuses a built
// preview while the viewport is unchanged; changing the viewport invalidates them because the
// relative location text depends on it.
class LazyPreviews {
public:
    LazyPreviews(std::vector<PreviewInput> inputs, std::vector<HeadingRef> headings,
                 ViewportRange viewport, Id currentFrame)
        : inputs_(std::move(inputs)), headings_(std::move(headings)), viewport_(viewport),
          currentFrame_(currentFrame), built_(inputs_.size()),
          builtFlags_(inputs_.size(), false) {}

    void setVisibleRange(std::size_t first, std::size_t last) {
        first = std::min(first, inputs_.size());
        last = std::min(last, inputs_.size());
        if (last < first) last = first;
        visibleFirst_ = first;
        visibleLast_ = last;
        visibilitySet_ = true;
        generateVisible();
    }

    void setViewport(ViewportRange viewport) {
        if (viewport.top == viewport_.top && viewport.bottom == viewport_.bottom) return;
        viewport_ = viewport;
        for (auto& preview : built_) preview.reset();
        builtFlags_.assign(inputs_.size(), false);
        if (visibilitySet_) generateVisible();
    }

    const Preview* preview(std::size_t row) const {
        if (row >= built_.size() || row >= builtFlags_.size() || !builtFlags_[row]) return nullptr;
        return &*built_[row];
    }

    bool isBuilt(std::size_t row) const {
        return row < builtFlags_.size() && builtFlags_[row];
    }

    std::size_t buildCount() const { return buildCount_; }
    std::size_t rowCount() const { return inputs_.size(); }
    const ViewportRange& viewport() const { return viewport_; }

private:
    void generateVisible() {
        for (std::size_t i = visibleFirst_; i < visibleLast_; ++i) {
            if (builtFlags_[i]) continue;
            built_[i] = buildPreview(inputs_[i], headings_, viewport_, currentFrame_);
            builtFlags_[i] = true;
            ++buildCount_;
        }
    }

    std::vector<PreviewInput> inputs_;
    std::vector<HeadingRef> headings_;
    ViewportRange viewport_;
    Id currentFrame_{};
    std::vector<std::optional<Preview>> built_;
    std::vector<bool> builtFlags_;
    std::size_t visibleFirst_{};
    std::size_t visibleLast_{};
    bool visibilitySet_{};
    std::size_t buildCount_{};
};

}  // namespace vf
