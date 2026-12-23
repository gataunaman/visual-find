#include "../src/alignment.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

void check(bool condition, const char* name) {
    if (!condition) throw std::runtime_error(name);
    std::cout << "PASS " << name << '\n';
}

namespace {

using namespace vf;

// Deterministic synthetic document panel rendered into a BGRA buffer. Rows carry compact 3x5
// text-like glyphs; the header and footer are static chrome outside the moving area.
struct PanelStyle {
    int width{180};
    int height{900};
    int header{80};
    int footer{20};
    int rowHeight{40};
    int glyphScale{3};
    bool repetitive{false};
    bool blank{false};
    bool invert{false};
    int labelSalt{};
};

class SeededPanel {
    PanelStyle style_;

    static const char* glyph(char c) {
        switch (c) {
        case 'R': return "110101110101101";
        case 'O': return "111101101101111";
        case 'W': return "101101101111111";
        case '0': return "111101101101111";
        case '1': return "010110010010111";
        case '2': return "111001111100111";
        case '3': return "111001111001111";
        case '4': return "101101111001001";
        case '5': return "111100111001111";
        case '6': return "111100111101111";
        case '7': return "111001001010010";
        case '8': return "111101111101111";
        case '9': return "111101111001111";
        default: return "000000000000000";
        }
    }

    static void setPixel(std::vector<unsigned char>& pixels, int width, int x, int y, int luma) {
        const std::size_t at = (static_cast<std::size_t>(y) * width + x) * 4;
        pixels[at] = pixels[at + 1] = pixels[at + 2] = static_cast<unsigned char>(luma);
        pixels[at + 3] = 255;
    }

    void fillRect(std::vector<unsigned char>& pixels, int x0, int y0, int w, int h, int luma) const {
        for (int y = y0; y < y0 + h; ++y)
            for (int x = x0; x < x0 + w; ++x)
                if (x >= 0 && y >= 0 && x < style_.width && y < style_.height)
                    setPixel(pixels, style_.width, x, y, luma);
    }

    void drawText(std::vector<unsigned char>& pixels, int x0, int y0, const std::string& text,
                  int luma) const {
        const int cell = style_.glyphScale;
        for (std::size_t i = 0; i < text.size(); ++i) {
            const char* bits = glyph(text[i]);
            for (int row = 0; row < 5; ++row)
                for (int col = 0; col < 3; ++col)
                    if (bits[row * 3 + col] == '1')
                        fillRect(pixels, x0 + int(i) * 4 * cell + col * cell,
                                 y0 + row * cell, cell, cell, luma);
        }
    }

public:
    explicit SeededPanel(PanelStyle style = {}) : style_(style) {}

    const PanelStyle& style() const { return style_; }
    int movingHeight() const { return style_.height - style_.header - style_.footer; }
    PanelArea movingArea() const { return {0, style_.header, style_.width, movingHeight()}; }
    PanelInsets insets() const { return {0, style_.header, 0, style_.footer}; }

    std::vector<unsigned char> render(int offset) const {
        const int width = style_.width, height = style_.height;
        const int background = style_.invert ? 20 : 240;
        const int foreground = style_.invert ? 235 : 25;
        std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                setPixel(pixels, width, x, y, background);

        // Fixed header and footer chrome: strong static features that must never be aligned.
        const int chromeTop = std::max(0, style_.header - 28);
        const int chromeBottom = std::max(chromeTop, style_.header - 8);
        for (int y = chromeTop; y < chromeBottom; ++y)
            for (int x = 12; x < width - 12; ++x)
                if (((x / 10) + (y / 4)) % 3 == 0)
                    setPixel(pixels, width, x, y, foreground);
        fillRect(pixels, 0, std::max(0, style_.header - 4), width, 2, foreground);
        if (style_.footer > 0)
            fillRect(pixels, 0, height - style_.footer + 4, width, 2, foreground);

        if (style_.blank) return pixels;

        const int textTop = 4;
        const int textHeight = 5 * style_.glyphScale;
        const int cell = style_.glyphScale;
        const int firstLocal = std::max(0, -offset);
        const int lastLocal = std::min(movingHeight(), style_.height - style_.footer - style_.header);
        for (int localY = firstLocal; localY < lastLocal; ++localY) {
            const int docY = offset + localY;
            int row = docY / style_.rowHeight;
            int ry = docY % style_.rowHeight;
            if (ry < 0) { ry += style_.rowHeight; --row; }
            if (ry < textTop || ry >= textTop + textHeight) continue;
            const int glyphRow = (ry - textTop) / cell;
            const int rowNumber = style_.repetitive ? 7 : row + 1 + style_.labelSalt;
            const std::string label = "ROW " + std::to_string(rowNumber);
            const int screenY = style_.header + localY;
            for (std::size_t i = 0; i < label.size(); ++i) {
                const char* bits = glyph(label[i]);
                for (int col = 0; col < 3; ++col)
                    if (bits[glyphRow * 3 + col] == '1')
                        fillRect(pixels, 14 + int(i) * 4 * cell + col * cell, screenY, cell, 1,
                                 foreground);
            }
        }
        return pixels;
    }
};

void fillRectRaw(std::vector<unsigned char>& pixels, int width, int x0, int y0, int w, int h,
                 int luma) {
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * width + x) * 4;
            pixels[at] = pixels[at + 1] = pixels[at + 2] = static_cast<unsigned char>(luma);
            pixels[at + 3] = 255;
        }
}

}  // namespace

int main() {
    try {
        using namespace vf;

        // --- worked example formulas and round trip mapping ---
        {
            const int paneTop = 150, fixedHeader = 80, fixedFooter = 20;
            const int movingHeight = 900 - fixedHeader - fixedFooter;
            check(movingHeight == 800 && fixedHeader == 80 && fixedFooter == 20,
                  "worked example pane has 800 px moving area between 80 header and 20 footer");
            const int oldOffset = 1200;
            const int oldLocalY = 620;
            const int newLocalY = 140;
            const int d = oldLocalY - newLocalY;
            check(d == 480 && overlapHeight(movingHeight, d) == 320,
                  "worked example line movement gives d=480 and 320 px overlap");
            const int newOffset = advanceOffset(oldOffset, d);
            check(newOffset == 1680, "offset_new = offset_old + d");
            const int oldDocumentY = documentY(oldOffset, oldLocalY);
            const int newDocumentY = documentY(newOffset, newLocalY);
            check(oldDocumentY == 1820 && newDocumentY == 1820,
                  "the line maps to document y=1820 in both views");
            check(desktopY(paneTop, fixedHeader, newDocumentY, newOffset) ==
                      paneTop + fixedHeader + newLocalY,
                  "desktop_y = pane_top + fixed_header + document_y - offset_current");
            const int secondDocumentY = documentY(newOffset, 500);
            check(secondDocumentY == 2180 && secondDocumentY != newDocumentY,
                  "second identical line at new y=500 maps to 2180 and stays distinct");
            check(advanceOffset(newOffset, -d) == oldOffset &&
                      documentY(advanceOffset(newOffset, -d), newLocalY + d) == 1820,
                  "reverse offset restores the earlier view and document position");
            check(overlapWidth(180, 0) == 180 && overlapHeight(800, 800) == 0,
                  "overlap helpers report full horizontal and zero vertical overlap");
        }

        // --- clear translation (worked example geometry, fixed header/footer excluded) ---
        const PanelStyle standard{180, 900, 80, 20, 40};
        const SeededPanel panel(standard);
        const auto oldFrame = panel.render(1200);
        const auto newFrame = panel.render(1680);
        {
            const FrameBuffer oldView{oldFrame.data(), standard.width, standard.height, 0};
            const FrameBuffer newView{newFrame.data(), standard.width, standard.height, 0};
            const AlignmentResult result = alignFrames(oldView, newView, panel.insets());
            check(result.confident && !result.ambiguous &&
                  result.status == AlignmentStatus::Confident,
                  "clear downward translation is confident");
            check(result.dx == 0 && result.dy == 480,
                  "clear downward translation recovers d=480 with dx=0");
            check(result.overlapWidth == 180 && result.overlapHeight == 320,
                  "reported overlap matches 320 px for d=480 in the 800 px moving area");
            check(result.supportingBands >= 2 && result.supportingPixels >= 128 &&
                  !result.candidates.empty() && result.candidates.front().supportSpan >= 16.0,
                  "clear translation has separated-band and pixel agreement");
            check(result.error <= 0.5 && result.margin >= 4.0,
                  "clear translation has low robust error and a clear margin");
        }

        // --- reverse/upward movement recovers negative d ---
        {
            const auto downFrame = panel.render(1680);
            const auto upFrame = panel.render(1200);
            const FrameBuffer oldView{downFrame.data(), standard.width, standard.height, 0};
            const FrameBuffer newView{upFrame.data(), standard.width, standard.height, 0};
            const AlignmentResult result = alignFrames(oldView, newView, panel.movingArea());
            check(result.confident && result.status == AlignmentStatus::Confident &&
                  result.dx == 0 && result.dy == -480,
                  "reverse scroll recovers negative d=-480");
            check(result.overlapHeight == 320 && result.supportingBands >= 2 &&
                  result.margin >= 4.0,
                  "reverse scroll keeps the same overlap and separated-band support");
        }

        // --- horizontal content shift dx is supported when enabled ---
        {
            const int w = standard.width, h = standard.height;
            std::vector<unsigned char> shifted = oldFrame;
            for (int y = standard.header; y < standard.height - standard.footer; ++y) {
                for (int x = 0; x < w; ++x) {
                    const std::size_t dst = (static_cast<std::size_t>(y) * w + x) * 4;
                    if (x + 3 < w) {
                        const std::size_t src = (static_cast<std::size_t>(y) * w + x + 3) * 4;
                        for (int c = 0; c < 4; ++c) shifted[dst + c] = oldFrame[src + c];
                    } else {
                        shifted[dst] = shifted[dst + 1] = shifted[dst + 2] = 240;
                        shifted[dst + 3] = 255;
                    }
                }
            }
            const FrameBuffer oldView{oldFrame.data(), w, h, 0};
            const FrameBuffer newView{shifted.data(), w, h, 0};
            AlignmentOptions options;
            options.maxHorizontalShift = 6;
            const AlignmentResult result = alignFrames(oldView, newView, panel.insets(), options);
            check(result.confident && result.dx == 3 && result.dy == 0 &&
                  result.overlapWidth == w - 3,
                  "horizontal shift dx=3 is recovered when horizontal search is enabled");
        }

        // --- repetitive identical rows spaced 32 px stay explicitly ambiguous ---
        {
            const PanelStyle repetitive{140, 220, 20, 20, 32, 3, true};
            const SeededPanel repeated(repetitive);
            const auto oldRepeated = repeated.render(0);
            const auto newRepeated = repeated.render(96);
            const FrameBuffer oldView{oldRepeated.data(), repetitive.width, repetitive.height, 0};
            const FrameBuffer newView{newRepeated.data(), repetitive.width, repetitive.height, 0};
            const AlignmentResult result = alignFrames(oldView, newView, repeated.movingArea());
            check(!result.confident && result.ambiguous &&
                  result.status == AlignmentStatus::Ambiguous,
                  "repetitive 32 px rows report an explicit ambiguous result");
            check(result.dx == 0 && result.dy == 0,
                  "ambiguous result does not silently commit to one shift");
            int tied = 0;
            bool separated = false;
            int firstDy = 0;
            for (const auto& candidate : result.candidates) {
                if (candidate.error <= result.error + 2.0) {
                    if (tied == 0) firstDy = candidate.dy;
                    else if (candidate.dy != firstDy &&
                             (candidate.dy - firstDy) % 32 == 0) separated = true;
                    ++tied;
                }
            }
            check(tied >= 2 && separated,
                  "ambiguous candidates include shifts separated by the 32 px row height");
        }

        // --- mostly blank page returns uncertain, not an invented shift ---
        {
            const PanelStyle blank{140, 220, 20, 20, 40, 3, false, true};
            const SeededPanel blankPanel(blank);
            auto oldBlank = blankPanel.render(0);
            auto newBlank = blankPanel.render(80);
            fillRectRaw(oldBlank, blank.width, 40, blank.header + 60, 18, 3, 25);
            fillRectRaw(newBlank, blank.width, 40, blank.header + 60, 18, 3, 25);
            const FrameBuffer oldView{oldBlank.data(), blank.width, blank.height, 0};
            const FrameBuffer newView{newBlank.data(), blank.width, blank.height, 0};
            const AlignmentResult result = alignFrames(oldView, newView, blankPanel.movingArea());
            check(!result.confident && result.status != AlignmentStatus::Confident &&
                  result.status != AlignmentStatus::NoOverlap,
                  "mostly blank page stays uncertain without inventing a shift");
            const AlignmentResult emptyResult =
                alignFrames(oldView, newView, PanelArea{0, blank.header, blank.width, 0});
            check(!emptyResult.confident &&
                  emptyResult.status == AlignmentStatus::InvalidInput,
                  "invalid moving area reports invalid input");
        }

        // --- a frame with one tiny perfect overlap cannot dominate ---
        {
            const PanelStyle blank{140, 220, 20, 20, 40, 3, false, true};
            const SeededPanel blankPanel(blank);
            auto oldTiny = blankPanel.render(0);
            auto newTiny = blankPanel.render(0);
            fillRectRaw(oldTiny, blank.width, 60, blank.header + 40, 6, 6, 25);
            fillRectRaw(newTiny, blank.width, 60, blank.header + 47, 6, 6, 25);
            const FrameBuffer oldView{oldTiny.data(), blank.width, blank.height, 0};
            const FrameBuffer newView{newTiny.data(), blank.width, blank.height, 0};
            const AlignmentResult result = alignFrames(oldView, newView, blankPanel.movingArea());
            check(!result.confident && result.status != AlignmentStatus::Confident &&
                  result.status != AlignmentStatus::NoOverlap,
                  "one tiny perfectly matching patch yields insufficient evidence");
            check(result.supportingPixels == 0 || result.supportingBands < 2,
                  "tiny overlap lacks separated supporting bands/pixels");
        }

        // --- zero shared content returns uncertainty, not a join ---
        {
            PanelStyle inverted = standard;
            inverted.invert = true;
            const SeededPanel invertedPanel(inverted);
            const auto otherFrame = invertedPanel.render(1200);
            const FrameBuffer oldView{oldFrame.data(), standard.width, standard.height, 0};
            const FrameBuffer newView{otherFrame.data(), standard.width, standard.height, 0};
            const AlignmentResult result = alignFrames(oldView, newView, panel.insets());
            check(!result.confident && result.status != AlignmentStatus::Confident &&
                  (result.status == AlignmentStatus::NoOverlap ||
                   result.status == AlignmentStatus::InsufficientEvidence),
                  "zero-overlap frames return uncertain rather than inventing a translation");
        }

        // --- a local edit inside the overlap does not corrupt the global estimate ---
        {
            auto editedFrame = newFrame;
            // Change one line in the new frame's overlap (new local y around 88..102).
            fillRectRaw(editedFrame, standard.width, 10, standard.header + 86, 140, 16, 240);
            fillRectRaw(editedFrame, standard.width, 20, standard.header + 90, 34, 8, 25);
            fillRectRaw(editedFrame, standard.width, 70, standard.header + 90, 50, 8, 25);
            const FrameBuffer oldView{oldFrame.data(), standard.width, standard.height, 0};
            const FrameBuffer newView{editedFrame.data(), standard.width, standard.height, 0};
            const AlignmentResult result = alignFrames(oldView, newView, panel.insets());
            check(result.confident && result.status == AlignmentStatus::Confident &&
                  result.dx == 0 && result.dy == 480,
                  "one edited line inside the overlap still recovers d=480");
            check(result.supportingBands >= 2 && result.supportingPixels >= 128 &&
                  result.error <= 1.0,
                  "edited band is excluded by median agreement and remaining bands still support");
        }

        // --- prior uncertainty can bound the search window ---
        {
            const FrameBuffer oldView{oldFrame.data(), standard.width, standard.height, 0};
            const FrameBuffer newView{newFrame.data(), standard.width, standard.height, 0};
            AlignmentOptions narrow;
            narrow.priorAvailable = true;
            narrow.priorDy = 478;
            narrow.priorUncertainty = 5;
            const AlignmentResult result = alignFrames(oldView, newView, panel.insets(), narrow);
            check(result.confident && result.dy == 480,
                  "prior offset with uncertainty window still confirms the shift inside it");
            AlignmentOptions away;
            away.priorAvailable = true;
            away.priorDy = 0;
            away.priorUncertainty = 10;
            const AlignmentResult missed = alignFrames(oldView, newView, panel.insets(), away);
            check(!missed.confident, "prior window that excludes the true shift does not invent it");
        }

        // --- invalid buffers are rejected explicitly ---
        {
            const FrameBuffer none{};
            const FrameBuffer ok{oldFrame.data(), standard.width, standard.height, 0};
            const AlignmentResult result = alignFrames(none, ok, panel.insets());
            check(!result.confident && result.status == AlignmentStatus::InvalidInput,
                  "missing pixels report invalid input");
        }

        std::cout << "All alignment tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
