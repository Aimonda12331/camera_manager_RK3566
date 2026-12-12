// =============================================================================
// nv12_painter.cpp - Khung, nền và chữ 5x7 trên NV12
// =============================================================================

#include "image/nv12_painter.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace image {

namespace {

// Font 5x7: mỗi ký tự 5 cột, mỗi cột 1 byte, bit 0 = hàng trên cùng
struct Glyph {
    char c;
    uint8_t col[5];
};

constexpr Glyph kFont[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00}}, {'?', {0x02, 0x01, 0x51, 0x09, 0x06}},
    {'.', {0x00, 0x60, 0x60, 0x00, 0x00}}, {':', {0x00, 0x36, 0x36, 0x00, 0x00}},
    {'-', {0x08, 0x08, 0x08, 0x08, 0x08}}, {'/', {0x20, 0x10, 0x08, 0x04, 0x02}},
    {'%', {0x23, 0x13, 0x08, 0x64, 0x62}}, {'_', {0x40, 0x40, 0x40, 0x40, 0x40}},
    {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}}, {'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
    {'2', {0x42, 0x61, 0x51, 0x49, 0x46}}, {'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
    {'4', {0x18, 0x14, 0x12, 0x7F, 0x10}}, {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
    {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}}, {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
    {'8', {0x36, 0x49, 0x49, 0x49, 0x36}}, {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
    {'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}}, {'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
    {'C', {0x3E, 0x41, 0x41, 0x41, 0x22}}, {'D', {0x7F, 0x41, 0x41, 0x22, 0x1C}},
    {'E', {0x7F, 0x49, 0x49, 0x49, 0x41}}, {'F', {0x7F, 0x09, 0x09, 0x01, 0x01}},
    {'G', {0x3E, 0x41, 0x41, 0x51, 0x32}}, {'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
    {'I', {0x00, 0x41, 0x7F, 0x41, 0x00}}, {'J', {0x20, 0x40, 0x41, 0x3F, 0x01}},
    {'K', {0x7F, 0x08, 0x14, 0x22, 0x41}}, {'L', {0x7F, 0x40, 0x40, 0x40, 0x40}},
    {'M', {0x7F, 0x02, 0x04, 0x02, 0x7F}}, {'N', {0x7F, 0x04, 0x08, 0x10, 0x7F}},
    {'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}}, {'P', {0x7F, 0x09, 0x09, 0x09, 0x06}},
    {'Q', {0x3E, 0x41, 0x51, 0x21, 0x5E}}, {'R', {0x7F, 0x09, 0x19, 0x29, 0x46}},
    {'S', {0x46, 0x49, 0x49, 0x49, 0x31}}, {'T', {0x01, 0x01, 0x7F, 0x01, 0x01}},
    {'U', {0x3F, 0x40, 0x40, 0x40, 0x3F}}, {'V', {0x1F, 0x20, 0x40, 0x20, 0x1F}},
    {'W', {0x7F, 0x20, 0x18, 0x20, 0x7F}}, {'X', {0x63, 0x14, 0x08, 0x14, 0x63}},
    {'Y', {0x03, 0x04, 0x78, 0x04, 0x03}}, {'Z', {0x61, 0x51, 0x49, 0x45, 0x43}},
};

const uint8_t* glyph(char c) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const Glyph& g : kFont)
        if (g.c == c) return g.col;
    return kFont[1].col;   // '?'
}

}  // namespace

Nv12Painter::Nv12Painter(uint8_t* data, int width, int height, int wstride, int hstride)
    : y_(data), uv_(data + static_cast<size_t>(wstride) * hstride), w_(width), h_(height), stride_(wstride) {}

Nv12Painter::Yuv Nv12Painter::toYuv(uint32_t rgb) {
    const int r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    auto clamp8 = [](int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); };
    // BT.601 "limited range", giống ảnh camera / bộ mã hóa dùng
    return {clamp8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16),
            clamp8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128),
            clamp8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128)};
}

void Nv12Painter::fillYuv(int x1, int y1, int x2, int y2, Yuv c) {
    x1 = std::max(x1, 0);
    y1 = std::max(y1, 0);
    x2 = std::min(x2, w_ - 1);
    y2 = std::min(y2, h_ - 1);
    if (x1 > x2 || y1 > y2) return;

    for (int y = y1; y <= y2; ++y) std::memset(y_ + static_cast<size_t>(y) * stride_ + x1, c.y, x2 - x1 + 1);

    // Mặt UV: mỗi cặp (U,V) phủ 2x2 điểm ảnh → tô theo ô 2x2 chứa vùng
    for (int y = y1 / 2; y <= y2 / 2; ++y) {
        uint8_t* row = uv_ + static_cast<size_t>(y) * stride_;
        for (int x = x1 / 2; x <= x2 / 2; ++x) {
            row[2 * x] = c.u;
            row[2 * x + 1] = c.v;
        }
    }
}

void Nv12Painter::fill(int x1, int y1, int x2, int y2, uint32_t rgb) { fillYuv(x1, y1, x2, y2, toYuv(rgb)); }

// Bresenham: đi theo trục dài, mỗi bước tô một đoạn ngắn 'thick' điểm theo trục kia
void Nv12Painter::line(int x1, int y1, int x2, int y2, uint32_t rgb, int thick) {
    const Yuv c = toYuv(rgb);
    thick = std::max(thick, 1);
    const int lo = thick / 2, hi = thick - 1 - lo;
    const int dx = std::abs(x2 - x1), dy = -std::abs(y2 - y1);
    const int sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1;
    const bool flat = dx >= -dy;
    int err = dx + dy;
    for (;;) {
        if (flat) fillYuv(x1, y1 - lo, x1, y1 + hi, c);
        else fillYuv(x1 - lo, y1, x1 + hi, y1, c);
        if (x1 == x2 && y1 == y2) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x1 += sx; }
        if (e2 <= dx) { err += dx; y1 += sy; }
    }
}

void Nv12Painter::rect(int x1, int y1, int x2, int y2, uint32_t rgb, int thick) {
    const Yuv c = toYuv(rgb);
    thick = std::max(thick, 1);
    fillYuv(x1, y1, x2, y1 + thick - 1, c);   // trên
    fillYuv(x1, y2 - thick + 1, x2, y2, c);   // dưới
    fillYuv(x1, y1, x1 + thick - 1, y2, c);   // trái
    fillYuv(x2 - thick + 1, y1, x2, y2, c);   // phải
}

int Nv12Painter::label(int x, int y, const std::string& text, int scale, uint32_t fg, uint32_t bg) {
    scale = std::max(scale, 1);
    const int tw = labelWidth(text, scale), th = labelHeight(scale);
    fill(x, y, x + tw - 1, y + th - 1, bg);

    // Chữ: chỉ ghi mặt Y (độ sáng) cho nét chữ sắc; màu nền giữ ở UV.
    // fg nên là trắng/đen để chữ đọc được trên mọi nền.
    const uint8_t fy = toYuv(fg).y;
    for (size_t i = 0; i < text.size(); ++i) {
        const uint8_t* g = glyph(text[i]);
        const int cx = x + scale + static_cast<int>(i) * 6 * scale;
        for (int col = 0; col < 5; ++col) {
            for (int row = 0; row < 7; ++row) {
                if (!(g[col] >> row & 1)) continue;
                const int px = cx + col * scale, py = y + scale + row * scale;
                for (int dy = 0; dy < scale; ++dy) {
                    const int yy = py + dy;
                    if (yy < 0 || yy >= h_) continue;
                    for (int dx = 0; dx < scale; ++dx) {
                        const int xx = px + dx;
                        if (xx >= 0 && xx < w_) y_[static_cast<size_t>(yy) * stride_ + xx] = fy;
                    }
                }
            }
        }
    }
    return tw;
}

}  // namespace image
