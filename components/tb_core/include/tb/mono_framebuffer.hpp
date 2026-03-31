#pragma once
// 128x64 1-bpp framebuffer in SSD1306 native layout: 8 pages x 128 columns, each byte holds a
// vertical strip of 8 pixels (LSB = top). The buffer can be sent to esp_lcd_panel_draw_bitmap()
// as-is, no conversion pass needed.

#include <array>
#include <cstddef>
#include <cstdint>

namespace tb {

class MonoFramebuffer {
public:
    static constexpr int kWidth = 128;
    static constexpr int kHeight = 64;
    static constexpr int kCharW = 6;  // 5 px glyph + 1 px spacing
    static constexpr int kCharH = 8;
    static constexpr int kCols = kWidth / kCharW;   // 21
    static constexpr int kRows = kHeight / kCharH;  // 8

    void clear() { buf_.fill(0); }
    void setPixel(int x, int y, bool on);
    bool getPixel(int x, int y) const;
    void hline(int x0, int x1, int y);
    void fillRect(int x, int y, int w, int h, bool on);
    /// Draw ASCII text at pixel position (y should be a multiple of 8 for crisp rendering).
    /// Returns the x after the last char. Text is clipped at the right edge.
    int drawText(int x, int y, const char* s, bool invert = false);
    /// Text row helper: row 0..7, invert draws a highlighted bar across the full width.
    void textRow(int row, const char* s, bool invert = false);
    /// Horizontal bar graph `w` px wide filled to `permille`.
    void bar(int x, int y, int w, int h, uint16_t permille);

    const uint8_t* data() const { return buf_.data(); }
    static constexpr size_t size() { return kWidth * kHeight / 8; }

private:
    void drawChar(int x, int y, char c, bool invert);
    std::array<uint8_t, kWidth * kHeight / 8> buf_{};
};

/// 5x7 glyph columns for ASCII 0x20..0x7E (LSB = top row). Unknown chars render as '?'.
const uint8_t* glyph5x7(char c);

}  // namespace tb
