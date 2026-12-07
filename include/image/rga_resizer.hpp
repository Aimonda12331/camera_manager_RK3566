#pragma once

// =============================================================================
// rga_resizer.hpp - Resize + đổi định dạng màu bằng phần cứng RGA (RK3566: RGA2)
//
//   NV12 2560x1440 (fd của MPP) ──RGA──► ảnh đích trong DmaBuffer của riêng nó
//
// Hai chế độ:
//   Stretch   : kéo giãn cho vừa khung đích (dùng khi cùng tỉ lệ, vd 16:9 → 640x360)
//   Letterbox : giữ tỉ lệ, phần thừa đệm màu xám 114 (chuẩn đầu vào YOLO 640x640)
//
//        2560x1440 ──letterbox──► ┌──────── 640 ────────┐
//                                 │ đệm (padY = 140)    │
//                                 │ ảnh 640x360         │ 640
//                                 │ đệm                 │
//                                 └─────────────────────┘
//   Tọa độ trên ảnh đích → ảnh gốc:  x0 = (x - padX) / scale,  y0 = (y - padY) / scale
//
// Module không phụ thuộc MPP: nguồn mô tả bằng ImageView (fd + kích thước + stride).
// Mỗi RgaResizer chỉ được gọi từ MỘT luồng.
// =============================================================================

#include <cstdint>
#include <string>

#include "image/dma_buffer.hpp"

namespace image {

enum class PixelFormat {
    NV12,       // YUV420SP: Y (w*h) + UV xen kẽ (w*h/2), 1.5 byte/điểm
    RGB888,     // R G B,     3 byte/điểm (đầu vào YOLO)
    BGR888,     // B G R,     3 byte/điểm (OpenCV)
    BGRX8888,   // B G R X,   4 byte/điểm (hiển thị X11)
};

// Số byte của 1 điểm ảnh trên một dòng (với NV12 là của mặt Y)
int bytesPerPixel(PixelFormat f);
const char* formatName(PixelFormat f);

// Mô tả một ảnh nằm trong dma-buf (không sở hữu bộ nhớ)
struct ImageView {
    int fd = -1;
    int width = 0, height = 0;     // kích thước ảnh thật
    int wstride = 0, hstride = 0;  // kích thước trong bộ nhớ, tính bằng ĐIỂM ẢNH (không phải byte)
    PixelFormat format = PixelFormat::NV12;
};

enum class Fit { Stretch, Letterbox };

class RgaResizer {
public:
    // Kích thước và định dạng đích cố định; bộ nhớ đích được cấp phát 1 lần ở đây.
    RgaResizer(int dstWidth, int dstHeight, PixelFormat dstFormat,
               Fit fit = Fit::Stretch, uint8_t padValue = 114);
    ~RgaResizer();

    // Giữ handle RGA của bộ nhớ đích → cấm copy
    RgaResizer(const RgaResizer&) = delete;
    RgaResizer& operator=(const RgaResizer&) = delete;

    // Chạy RGA (đồng bộ: hàm trả về khi ảnh đích đã ghi xong). false nếu lỗi.
    bool process(const ImageView& src);

    // Ảnh đích (hợp lệ tới lần process() tiếp theo)
    ImageView output() const;
    const DmaBuffer& buffer() const { return buf_; }

    // Thông số letterbox của lần process() gần nhất (Stretch: scale theo trục x, pad = 0)
    float scale() const { return scale_; }
    int padX() const { return padX_; }
    int padY() const { return padY_; }

    // Vùng ảnh nằm trong ảnh đích + kích thước nguồn của lần process() gần nhất.
    // Đổi tọa độ đích → nguồn: xNguồn = (x - rectX) * srcWidth / rectW (đúng cho cả Stretch và Letterbox)
    int rectX() const { return rectX_; }
    int rectY() const { return rectY_; }
    int rectW() const { return rectW_; }
    int rectH() const { return rectH_; }
    int srcWidth() const { return lastSrcW_; }
    int srcHeight() const { return lastSrcH_; }

    double lastMs() const { return lastMs_; }   // thời gian RGA của lần gần nhất

    // Ghi ảnh đích ra file thô (bỏ phần đệm stride). Xem bằng ffmpeg -f rawvideo ...
    bool writeRaw(const std::string& path) const;

private:
    void computeLayout(int srcW, int srcH);   // tính rect đích + đệm khi nguồn đổi kích thước

    int dstW_, dstH_, dstWStride_, dstHStride_;
    PixelFormat dstFmt_;
    Fit fit_;
    uint8_t padValue_;
    DmaBuffer buf_;
    uint32_t dstHandle_ = 0;   // rga_buffer_handle_t của buf_, import 1 lần dùng mãi

    int lastSrcW_ = 0, lastSrcH_ = 0;          // để biết khi nào phải tính lại layout
    int rectX_ = 0, rectY_ = 0, rectW_ = 0, rectH_ = 0;   // vùng ảnh nằm trong đích
    float scale_ = 1.f;
    int padX_ = 0, padY_ = 0;
    double lastMs_ = 0;
    bool loggedError_ = false;
};

}  // namespace image
