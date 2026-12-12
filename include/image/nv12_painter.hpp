#pragma once

// =============================================================================
// nv12_painter.hpp - Vẽ khung chữ nhật, đoạn thẳng và chữ lên ảnh NV12 bằng CPU
//
// Dùng để vẽ kết quả nhận diện lên video trước khi mã hóa. Chỉ vẽ viền + nhãn
// nên chỉ chạm vài nghìn điểm ảnh / khung → rẻ, không cần đổi sang RGB.
//
// NV12: mặt Y (độ sáng) đủ phân giải, mặt UV (màu) bằng 1/2 mỗi chiều.
// Màu RGB được đổi sang YUV (BT.601) một lần rồi ghi thẳng vào 2 mặt.
//
// Chữ: font bitmap 5x7 có sẵn trong code (A-Z, 0-9, . : - / % _ khoảng trắng),
// chữ thường tự đổi thành chữ hoa, ký tự lạ thành '?'.
//
// Nhớ bọc bằng DmaBuffer::beginCpuAccess(true) / endCpuAccess(true) khi vẽ lên dma-buf.
// =============================================================================

#include <cstdint>
#include <string>

namespace image {

class Nv12Painter {
public:
    // data: đầu mặt Y. wstride: byte mỗi dòng. hstride: số dòng mặt Y (UV nằm ở data + wstride*hstride)
    Nv12Painter(uint8_t* data, int width, int height, int wstride, int hstride);

    // Viền chữ nhật (x1,y1)-(x2,y2), dày thick điểm ảnh, màu 0xRRGGBB
    void rect(int x1, int y1, int x2, int y2, uint32_t rgb, int thick);

    // Đoạn thẳng (x1,y1)-(x2,y2) bất kỳ hướng, dày thick điểm ảnh (viền vùng cảnh báo)
    void line(int x1, int y1, int x2, int y2, uint32_t rgb, int thick);

    // Chữ nhật đặc
    void fill(int x1, int y1, int x2, int y2, uint32_t rgb);

    // Chữ trên nền màu: góc trên trái (x, y), mỗi chấm font = scale điểm ảnh.
    // Trả về chiều rộng đã vẽ (điểm ảnh).
    int label(int x, int y, const std::string& text, int scale, uint32_t fg, uint32_t bg);

    // Kích thước khối chữ label() sẽ vẽ (để canh vị trí trước khi vẽ)
    static int labelWidth(const std::string& text, int scale) { return (static_cast<int>(text.size()) * 6 + 2) * scale; }
    static int labelHeight(int scale) { return 9 * scale; }

private:
    struct Yuv { uint8_t y, u, v; };
    static Yuv toYuv(uint32_t rgb);
    void fillYuv(int x1, int y1, int x2, int y2, Yuv c);   // đã kẹp vào trong ảnh

    uint8_t* y_;
    uint8_t* uv_;
    int w_, h_, stride_;
};

}  // namespace image
