#pragma once
// Deterministic generated image-only document fixture (no text controls, no accessibility).
// Ground truth (row text, hidden row IDs, true offsets) stays outside the scanned code; callers
// give the scanner only rendered pixels and crop-local OCR results, exactly like a live target.
#include "../src/raster.hpp"
#include "../src/search.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace raster_fixture {

using namespace vf;

struct FixtureRow {
    Id hiddenId{};
    std::wstring text;   // '\n' separates visual lines inside the same row
    int height{0};       // 0 -> derived from lines
    bool blank{false};
    int x{14};
};

struct RasterFixtureConfig {
    int width{180};
    int height{800};
    int header{0};
    int footer{0};
    int bodyTop{0};       // top padding inside the moving interior
    int rowHeight{32};
    int lineHeight{15};   // 5 rows * glyphScale 3
    int glyphScale{3};
    int lineGap{4};
    std::vector<FixtureRow> rows;
    std::wstring stickyHeader;
    int stickyTop{4};
    int stickyX{14};
    bool invert{false};
};

struct GroundLine {
    Id hiddenId{};
    std::wstring text;
    int x{};
    int docTop{};     // document coordinate relative to moving interior top
    int height{};
    int lineInRow{};
};

class RasterFixture {
    RasterFixtureConfig config_;
    std::vector<GroundLine> lines_;
    std::vector<int> rowTops_;
    std::vector<int> rowHeights_;
    int contentHeight_{};

    static const char* glyph(wchar_t c) {
        switch (c) {
        case 'A': return "010101111101101";
        case 'B': return "110101110101110";
        case 'C': return "011100100100011";
        case 'D': return "110101101101110";
        case 'E': return "111100110100111";
        case 'F': return "111100110100100";
        case 'G': return "011100101101011";
        case 'H': return "101101111101101";
        case 'I': return "111010010010111";
        case 'J': return "001001001101011";
        case 'K': return "101101110101101";
        case 'L': return "100100100100111";
        case 'M': return "101111111101101";
        case 'N': return "101101101101101";
        case 'O': return "111101101101111";
        case 'P': return "111101111100100";
        case 'Q': return "111101101111001";
        case 'R': return "110101110101101";
        case 'S': return "011100010001110";
        case 'T': return "111010010010010";
        case 'U': return "101101101101111";
        case 'V': return "101101101101010";
        case 'W': return "101101111111101";
        case 'X': return "101101010101101";
        case 'Y': return "101101010010010";
        case 'Z': return "111001010100111";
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
        case '-': return "000000111000000";
        case '.': return "000000000000010";
        case ':': return "000010000010000";
        case '/': return "001001010100100";
        default: return "000000000000000";
        }
    }
    static wchar_t upper(wchar_t c) {
        if (c >= L'a' && c <= L'z') return wchar_t(c - L'a' + L'A');
        return c;
    }
    // Deterministic marker derived from row text so visually distinct rows stay distinguishable
    // to alignment; rows with identical text get identical markers (preserving repetitive-row
    // ambiguity cases).
    static unsigned rowHash(const std::wstring& text) {
        unsigned hash = 2166136261u;
        for (wchar_t c : text) {
            hash ^= static_cast<unsigned>(c & 0xFF);
            hash *= 16777619u;
        }
        return hash;
    }
    static std::vector<std::wstring> splitLines(const std::wstring& text) {
        std::vector<std::wstring> result;
        std::wstring current;
        for (wchar_t c : text) {
            if (c == L'\n' || c == L'\r') {
                if (c == L'\r') continue;
                result.push_back(current);
                current.clear();
            } else {
                current += c;
            }
        }
        result.push_back(current);
        if (result.empty()) result.push_back(L"");
        return result;
    }
    int lineIndex(const FixtureRow& row) const {
        return int(splitLines(row.text).size());
    }
    int deriveHeight(const FixtureRow& row) const {
        if (row.height > 0) return row.height;
        const int count = lineIndex(row);
        if (count <= 1) return config_.rowHeight;
        return config_.rowHeight + (count - 1) * (config_.lineHeight + config_.lineGap);
    }
    int textWidth(const std::wstring& text) const {
        if (text.empty()) return 0;
        return std::max(1, int(text.size()) * 4 * config_.glyphScale - config_.glyphScale);
    }
    void setPixel(std::vector<unsigned char>& pixels, int x, int y, int luma) const {
        if (x < 0 || y < 0 || x >= config_.width || y >= config_.height) return;
        const std::size_t at = (static_cast<std::size_t>(y) * config_.width + x) * 4;
        pixels[at] = pixels[at + 1] = pixels[at + 2] = static_cast<unsigned char>(luma);
        pixels[at + 3] = 255;
    }
    void fillRect(std::vector<unsigned char>& pixels, int x, int y, int w, int h, int luma) const {
        for (int yy = y; yy < y + h; ++yy)
            for (int xx = x; xx < x + w; ++xx)
                setPixel(pixels, xx, yy, luma);
    }
    void drawText(std::vector<unsigned char>& pixels, int x, int y, const std::wstring& text,
                  int luma) const {
        const int cell = config_.glyphScale;
        for (std::size_t i = 0; i < text.size(); ++i) {
            const char* bits = glyph(upper(text[i]));
            if (text[i] == L' ') continue;
            for (int row = 0; row < 5; ++row)
                for (int col = 0; col < 3; ++col)
                    if (bits[row * 3 + col] == '1')
                        fillRect(pixels, x + int(i) * 4 * cell + col * cell,
                                 y + row * cell, cell, cell, luma);
        }
    }
    void drawStaticChrome(std::vector<unsigned char>& pixels, int luma) const {
        // A fixed diagonal motif inside the header and footer; alignment must never align it.
        if (config_.header >= 24) {
            for (int y = 4; y < config_.header - 4; ++y)
                for (int x = 10; x < config_.width - 10; ++x)
                    if (((x / 9) + (y / 4)) % 3 == 0) setPixel(pixels, x, y, luma);
            fillRect(pixels, 0, config_.header - 3, config_.width, 2, luma);
        }
        if (config_.footer > 0) fillRect(pixels, 0, config_.height - config_.footer + 3, config_.width, 2, luma);
    }
    int frameYForLine(const GroundLine& line, int offset) const {
        return config_.header + config_.bodyTop + line.docTop - offset;
    }
public:
    explicit RasterFixture(RasterFixtureConfig config) : config_(std::move(config)) {
        int top = 0;
        for (const auto& row : config_.rows) {
            const int height = deriveHeight(row);
            rowTops_.push_back(top);
            rowHeights_.push_back(height);
            if (!row.blank) {
                const auto parts = splitLines(row.text);
                for (std::size_t i = 0; i < parts.size(); ++i) {
                    GroundLine line;
                    line.hiddenId = row.hiddenId;
                    line.text = parts[i];
                    line.x = row.x;
                    line.docTop = top + int(i) * (config_.lineHeight + config_.lineGap);
                    line.height = config_.lineHeight;
                    line.lineInRow = int(i);
                    lines_.push_back(std::move(line));
                }
            }
            top += height;
        }
        contentHeight_ = top;
    }

    const RasterFixtureConfig& config() const { return config_; }
    int contentHeight() const { return contentHeight_; }
    int movingHeight() const { return config_.height - config_.header - config_.footer; }
    int maxOffset() const { return std::max(0, contentHeight_ - movingHeight()); }
    PanelInsets insets() const { return PanelInsets{0, config_.header, 0, config_.footer}; }
    const std::vector<GroundLine>& groundLines() const { return lines_; }
    const std::vector<int>& rowTops() const { return rowTops_; }
    const std::vector<int>& rowHeights() const { return rowHeights_; }
    Id rowAtDocumentY(std::int64_t docY) const {
        for (std::size_t i = 0; i < config_.rows.size(); ++i) {
            if (i >= rowTops_.size() || i >= rowHeights_.size()) break;
            if (docY >= rowTops_[i] && docY < rowTops_[i] + rowHeights_[i])
                return config_.rows[i].hiddenId;
        }
        return 0;
    }
    int rowTop(Id hiddenId) const {
        for (std::size_t i = 0; i < config_.rows.size(); ++i)
            if (config_.rows[i].hiddenId == hiddenId && i < rowTops_.size()) return rowTops_[i];
        return -1;
    }

    std::vector<unsigned char> render(int offset) const {
        const int width = config_.width, height = config_.height;
        const int background = config_.invert ? 20 : 240;
        const int foreground = config_.invert ? 235 : 25;
        std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) setPixel(pixels, x, y, background);
        drawStaticChrome(pixels, foreground);
        for (const auto& line : lines_) {
            const int y = frameYForLine(line, offset);
            if (y + line.height <= config_.header || y >= height - config_.footer) continue;
            drawText(pixels, line.x, y, line.text, foreground);
        }
        for (std::size_t i = 0; i < config_.rows.size() && i < rowTops_.size(); ++i) {
            const auto& row = config_.rows[i];
            if (row.blank || row.text.empty()) continue;
            const int rowY = config_.header + config_.bodyTop + rowTops_[i] - offset;
            if (rowY + rowHeights_[i] <= config_.header || rowY >= height - config_.footer) continue;
            const unsigned bits = rowHash(row.text);
            const int markerY = rowY + std::max(0, rowHeights_[i] - 7);
            for (int bit = 0; bit < 16; ++bit) {
                if ((bits >> (bit % 32)) & 1u)
                    fillRect(pixels, 10 + bit * 7, markerY, 4, 3, foreground);
            }
        }
        // Sticky chrome paints above moving body content on an opaque strip; body text behind it
        // is occluded across the full viewport width.
        if (!config_.stickyHeader.empty()) {
            fillRect(pixels, 0, config_.stickyTop, width, config_.lineHeight, background);
            drawText(pixels, config_.stickyX, config_.stickyTop, config_.stickyHeader, foreground);
        }
        return pixels;
    }

    FrameBuffer view(const std::vector<unsigned char>& pixels) const {
        return FrameBuffer{pixels.data(), config_.width, config_.height, 0};
    }

    // Returns word boxes clipped to the crop and translated to crop-local coordinates (what an
    // OCR engine receives). Ground truth supplies the words; the scanner only sees pixel crops.
    std::vector<Word> recognizeCrop(int offset, const CropRect& crop) const {
        std::vector<Word> result;
        if (crop.width <= 0 || crop.height <= 0) return result;
        const int paneTop = config_.header;
        const int paneBottom = config_.height - config_.footer;
        unsigned lineCounter = 0;
        if (!config_.stickyHeader.empty()) {
            const int y = config_.stickyTop;
            const Box box{double(config_.stickyX), double(y),
                          double(textWidth(config_.stickyHeader)), double(config_.lineHeight)};
            if (contained(box, crop) && y >= paneTop && y + box.height <= paneBottom) {
                appendWords(result, config_.stickyHeader, box, crop, lineCounter++);
            }
        }
        const Box stickyBox{double(config_.stickyX), double(config_.stickyTop),
                            double(textWidth(config_.stickyHeader)), double(config_.lineHeight)};
        for (const auto& line : lines_) {
            const int y = frameYForLine(line, offset);
            if (y < paneTop || y + line.height > paneBottom) continue;
            const Box box{double(line.x), double(y), double(textWidth(line.text)), double(line.height)};
            if (!contained(box, crop)) continue;
            // Body text under the opaque sticky strip is occluded and not visible to recognition.
            if (!config_.stickyHeader.empty() &&
                box.y < config_.stickyTop + config_.lineHeight &&
                box.y + box.height > config_.stickyTop) continue;
            appendWords(result, line.text, box, crop, lineCounter++);
        }
        return result;
    }

    // Full-pane recognition reference at native resolution, translated to frame coordinates.
    std::vector<Word> recognizeFrame(int offset) const {
        const CropRect crop{0, config_.header, config_.width, movingHeight()};
        return cropWordsToFrame(recognizeCrop(offset, crop), crop);
    }

    static bool intersects(const Box& box, const CropRect& crop) {
        return box.x < crop.x + crop.width && box.x + box.width > crop.x &&
               box.y < crop.y + crop.height && box.y + box.height > crop.y;
    }
    static bool boxIntersects(const Box& a, const Box& b) {
        return a.x < b.x + b.width && a.x + a.width > b.x &&
               a.y < b.y + b.height && a.y + a.height > b.y;
    }
    // A clipped OCR crop normally cannot produce a reliable word box; require full containment.
    static bool contained(const Box& box, const CropRect& crop) {
        return box.x >= crop.x && box.y >= crop.y &&
               box.x + box.width <= crop.x + crop.width &&
               box.y + box.height <= crop.y + crop.height;
    }

private:
    static void appendWords(std::vector<Word>& result, const std::wstring& text, const Box& lineBox,
                            const CropRect& crop, unsigned line) {
        std::size_t start = 0;
        const int scale = 2;  // word x spacing below uses fixture glyphScale via box proportion
        (void)scale;
        while (start < text.size()) {
            while (start < text.size() && text[start] == L' ') ++start;
            if (start >= text.size()) break;
            std::size_t end = start;
            while (end < text.size() && text[end] != L' ') ++end;
            // Estimate each word's horizontal extent proportionally along the line box.
            const double totalChars = std::max<std::size_t>(1, text.size());
            const double left = lineBox.x + lineBox.width * (double(start) / totalChars);
            const double right = lineBox.x + lineBox.width * (double(end) / totalChars);
            Box wordBox{left - crop.x, lineBox.y - crop.y, std::max(1.0, right - left), lineBox.height};
            result.push_back(Word{text.substr(start, end - start), wordBox, line});
            start = end;
        }
    }
};

// Convenience generator: numbered rows with optional repeated labels at selected row indices.
inline RasterFixtureConfig numberedRows(int count, int width = 180, int height = 800,
                                        int rowHeight = 32) {
    RasterFixtureConfig config;
    config.width = width;
    config.height = height;
    config.rowHeight = rowHeight;
    config.rows.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        FixtureRow row;
        row.hiddenId = Id(i + 1);
        row.text = L"ROW " + std::to_wstring(i + 1);
        config.rows.push_back(std::move(row));
    }
    return config;
}

}  // namespace raster_fixture
