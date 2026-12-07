// =============================================================================
// rga_resizer.cpp - Resize + đổi màu bằng RGA qua thư viện im2d (librga)
//
// Trình tự im2d:
//   importbuffer_fd(fd, ...)  → handle   (báo cho driver RGA biết vùng nhớ)
//   wrapbuffer_handle(handle, w, h, fmt, wstride, hstride) → rga_buffer_t
//   improcess(src, dst, srect, drect, IM_SYNC)  → RGA làm resize + đổi màu 1 lượt
//   releasebuffer_handle(handle)
//
// Bộ nhớ đích: import 1 lần trong constructor.
// Bộ nhớ nguồn: là buffer của MPP, xoay vòng trong một pool → import mỗi lần gọi
// (chi phí nhỏ so với thời gian RGA chạy).
// =============================================================================

#include "image/rga_resizer.hpp"

#include <im2d.hpp>
#include <rga.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "camera/log.hpp"

namespace image {

namespace {

int toRgaFormat(PixelFormat f) {
    switch (f) {
        case PixelFormat::NV12:     return RK_FORMAT_YCbCr_420_SP;
        case PixelFormat::RGB888:   return RK_FORMAT_RGB_888;
        case PixelFormat::BGR888:   return RK_FORMAT_BGR_888;
        case PixelFormat::BGRX8888: return RK_FORMAT_BGRX_8888;
    }
    return RK_FORMAT_RGB_888;
}

// Kích thước buffer theo stride
size_t bufferSize(int wstride, int hstride, PixelFormat f) {
    const size_t plane = static_cast<size_t>(wstride) * hstride;
    return f == PixelFormat::NV12 ? plane * 3 / 2 : plane * bytesPerPixel(f);
}

inline int alignUp(int v, int a) { return (v + a - 1) / a * a; }
inline int even(int v) { return v & ~1; }   // làm tròn xuống số chẵn (YUV420 cần vậy)

}  // namespace

int bytesPerPixel(PixelFormat f) {
    switch (f) {
        case PixelFormat::NV12:     return 1;   // mặt Y
        case PixelFormat::RGB888:
        case PixelFormat::BGR888:   return 3;
        case PixelFormat::BGRX8888: return 4;
    }
    return 3;
}

const char* formatName(PixelFormat f) {
    switch (f) {
        case PixelFormat::NV12:     return "NV12";
        case PixelFormat::RGB888:   return "RGB888";
        case PixelFormat::BGR888:   return "BGR888";
        case PixelFormat::BGRX8888: return "BGRX8888";
    }
    return "?";
}

// -----------------------------------------------------------------------------
// Cấp phát bộ nhớ đích + import vào RGA (1 lần)
// -----------------------------------------------------------------------------
RgaResizer::RgaResizer(int dstWidth, int dstHeight, PixelFormat dstFormat, Fit fit, uint8_t padValue)
    : dstW_(dstWidth), dstH_(dstHeight),
      // RGA yêu cầu stride theo chiều ngang căn lề 16 điểm ảnh
      dstWStride_(alignUp(dstWidth, 16)),
      // NV12 thường đưa vào bộ mã hóa MPP → căn số dòng lên bội 16 (vd 1080 → 1088)
      dstHStride_(dstFormat == PixelFormat::NV12 ? alignUp(dstHeight, 16) : dstHeight),
      dstFmt_(dstFormat), fit_(fit), padValue_(padValue),
      buf_(bufferSize(dstWStride_, dstHStride_, dstFormat)) {
    dstHandle_ = importbuffer_fd(buf_.fd(), static_cast<int>(buf_.size()));
    if (!dstHandle_) throw std::runtime_error("RgaResizer: importbuffer_fd (đích) lỗi");
}

RgaResizer::~RgaResizer() {
    if (dstHandle_) releasebuffer_handle(dstHandle_);
}

ImageView RgaResizer::output() const {
    ImageView v;
    v.fd = buf_.fd();
    v.width = dstW_;
    v.height = dstH_;
    v.wstride = dstWStride_;
    v.hstride = dstHStride_;
    v.format = dstFmt_;
    return v;
}

// -----------------------------------------------------------------------------
// Tính vùng ảnh nằm trong khung đích và tô phần đệm.
// Chỉ chạy khi nguồn đổi kích thước: RGA mỗi khung chỉ ghi vào vùng ảnh, phần
// đệm giữ nguyên nên tô 1 lần bằng CPU là đủ.
// -----------------------------------------------------------------------------
void RgaResizer::computeLayout(int srcW, int srcH) {
    lastSrcW_ = srcW;
    lastSrcH_ = srcH;

    if (fit_ == Fit::Stretch) {
        rectX_ = rectY_ = 0;
        rectW_ = dstW_;
        rectH_ = dstH_;
        scale_ = static_cast<float>(dstW_) / srcW;
        padX_ = padY_ = 0;
        return;
    }

    // Letterbox: thu nhỏ theo cạnh "chật" hơn để ảnh nằm trọn trong khung đích
    scale_ = std::min(static_cast<float>(dstW_) / srcW, static_cast<float>(dstH_) / srcH);
    rectW_ = even(static_cast<int>(srcW * scale_ + 0.5f));
    rectH_ = even(static_cast<int>(srcH * scale_ + 0.5f));
    rectX_ = even((dstW_ - rectW_) / 2);
    rectY_ = even((dstH_ - rectH_) / 2);
    padX_ = rectX_;
    padY_ = rectY_;

    // Tô cả khung đích bằng màu đệm (vùng ảnh sẽ bị RGA ghi đè ngay sau đó)
    buf_.beginCpuAccess(true);
    if (dstFmt_ == PixelFormat::NV12) {
        const size_t ySize = static_cast<size_t>(dstWStride_) * dstHStride_;
        std::memset(buf_.data(), padValue_, ySize);         // Y = độ sáng xám
        std::memset(buf_.data() + ySize, 128, ySize / 2);   // UV = 128: không màu
    } else {
        std::memset(buf_.data(), padValue_, buf_.size());   // R = G = B = padValue
    }
    buf_.endCpuAccess(true);

    camera::logLine("[rga] letterbox " + std::to_string(srcW) + "x" + std::to_string(srcH) +
                    " → " + std::to_string(rectW_) + "x" + std::to_string(rectH_) +
                    " tại (" + std::to_string(rectX_) + "," + std::to_string(rectY_) +
                    ") trong " + std::to_string(dstW_) + "x" + std::to_string(dstH_));
}

// -----------------------------------------------------------------------------
// Một lần resize + đổi màu
// -----------------------------------------------------------------------------
bool RgaResizer::process(const ImageView& src) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();

    if (src.width != lastSrcW_ || src.height != lastSrcH_) computeLayout(src.width, src.height);

    // Import buffer nguồn theo stride (MPP: 2752x1440 cho ảnh 2560x1440)
    rga_buffer_handle_t srcHandle =
        importbuffer_fd(src.fd, static_cast<int>(bufferSize(src.wstride, src.hstride, src.format)));
    if (!srcHandle) {
        if (!loggedError_) camera::logLine("[rga] importbuffer_fd (nguồn) lỗi", true);
        loggedError_ = true;
        return false;
    }

    rga_buffer_t s = wrapbuffer_handle(srcHandle, src.width, src.height,
                                       toRgaFormat(src.format), src.wstride, src.hstride);
    rga_buffer_t d = wrapbuffer_handle(dstHandle_, dstW_, dstH_,
                                       toRgaFormat(dstFmt_), dstWStride_, dstHStride_);

    im_rect srect{0, 0, src.width, src.height};   // lấy toàn bộ ảnh nguồn
    im_rect drect{rectX_, rectY_, rectW_, rectH_}; // ghi vào vùng ảnh của đích
    im_rect prect{};                              // không dùng ảnh thứ ba (pattern)
    rga_buffer_t pat{};

    // RGA tự resize (nếu srect, drect khác kích thước) và đổi màu (nếu khác format)
    IM_STATUS st = improcess(s, d, pat, srect, drect, prect, -1, nullptr, nullptr, IM_SYNC);
    releasebuffer_handle(srcHandle);

    lastMs_ = std::chrono::duration<double, std::milli>(clock::now() - t0).count();

    if (st != IM_STATUS_SUCCESS) {
        if (!loggedError_)
            camera::logLine(std::string("[rga] improcess lỗi: ") + imStrError(st), true);
        loggedError_ = true;
        return false;
    }
    loggedError_ = false;
    return true;
}

// -----------------------------------------------------------------------------
// Ghi ảnh đích ra file thô, bỏ phần đệm stride
// -----------------------------------------------------------------------------
bool RgaResizer::writeRaw(const std::string& path) const {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;

    buf_.beginCpuAccess();   // CPU sắp đọc dữ liệu RGA vừa ghi
    const uint8_t* p = buf_.data();
    const size_t rowBytes    = static_cast<size_t>(dstW_) * bytesPerPixel(dstFmt_);
    const size_t strideBytes = static_cast<size_t>(dstWStride_) * bytesPerPixel(dstFmt_);
    for (int r = 0; r < dstH_; ++r) std::fwrite(p + r * strideBytes, 1, rowBytes, fp);
    if (dstFmt_ == PixelFormat::NV12) {
        const uint8_t* uv = p + static_cast<size_t>(dstWStride_) * dstHStride_;
        for (int r = 0; r < dstH_ / 2; ++r) std::fwrite(uv + r * strideBytes, 1, rowBytes, fp);
    }
    buf_.endCpuAccess();

    std::fclose(fp);
    return true;
}

}  // namespace image
