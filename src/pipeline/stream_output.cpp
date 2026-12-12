// =============================================================================
// stream_output.cpp - RGA → vẽ → mã hóa → phát
// =============================================================================

#include "pipeline/stream_output.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "camera/log.hpp"
#include "detect/postprocess.hpp"
#include "image/nv12_painter.hpp"

namespace pipeline {

namespace {

encode::EncoderConfig encoderConfig(const camera::StreamConfig& cfg, const image::ImageView& out) {
    encode::EncoderConfig e;
    e.width = cfg.width;
    e.height = cfg.height;
    e.horStride = out.wstride;
    e.verStride = out.hstride;
    e.fps = cfg.fps;
    e.bitrateKbps = cfg.bitrateKbps;
    return e;
}

}  // namespace

StreamOutput::StreamOutput(const std::string& name, const camera::StreamConfig& cfg, const std::string& url)
    : name_(name),
      url_(url),
      // Letterbox (đệm đen) để không méo hình nếu tỉ lệ khác camera; cùng tỉ lệ thì không có đệm
      rga_(cfg.width, cfg.height, image::PixelFormat::NV12, image::Fit::Letterbox, 16),
      enc_(encoderConfig(cfg, rga_.output())),
      pub_(url),
      thick_(std::max(2, cfg.height / 240)),       // 720p: 3 điểm ảnh
      textScale_(std::max(1, cfg.height / 240)) {  // 720p: chữ cao 27 điểm ảnh
    camera::logLine("[" + name_ + "] phát lại " + std::to_string(cfg.width) + "x" +
                    std::to_string(cfg.height) + " → " + url_);
}

void StreamOutput::draw(const std::vector<detect::Detection>& dets, const std::vector<Zone>& zones,
                        const std::string& info) {
    const image::ImageView o = rga_.output();
    const image::DmaBuffer& b = rga_.buffer();
    image::Nv12Painter painter(b.data(), o.width, o.height, o.wstride, o.hstride);

    // Tọa độ ảnh gốc → video phát: theo vùng ảnh RGA đã đặt trong khung (giống InputMapping, ngược lại)
    const float sx = static_cast<float>(rga_.rectW()) / rga_.srcWidth();
    const float sy = static_cast<float>(rga_.rectH()) / rga_.srcHeight();
    const int ox = rga_.rectX(), oy = rga_.rectY();
    const int th = image::Nv12Painter::labelHeight(textScale_);

    // Vùng cảnh báo vẽ trước (nằm dưới khung vật thể): vàng = trống, đỏ = có vật thể
    for (const auto& z : zones) {
        const uint32_t color = z.alert ? 0xE01B24 : 0xF5C211;
        auto px = [&](const std::pair<float, float>& p) {
            return std::pair<int, int>{ox + static_cast<int>(p.first * rga_.rectW()),
                                       oy + static_cast<int>(p.second * rga_.rectH())};
        };
        for (size_t i = 0; i < z.points.size(); ++i) {
            const auto [x1, y1] = px(z.points[i]);
            const auto [x2, y2] = px(z.points[(i + 1) % z.points.size()]);
            painter.line(x1, y1, x2, y2, color, thick_);
        }
        if (!z.points.empty()) {
            const auto [lx, ly] = px(z.points[0]);
            painter.label(lx, ly, z.name, textScale_, z.alert ? 0xFFFFFF : 0x000000, color);
        }
    }

    for (const auto& d : dets) {
        const int x1 = ox + static_cast<int>(d.x1 * sx), y1 = oy + static_cast<int>(d.y1 * sy);
        const int x2 = ox + static_cast<int>(d.x2 * sx), y2 = oy + static_cast<int>(d.y2 * sy);
        const uint32_t color = detect::classColor(d.classId);
        painter.rect(x1, y1, x2, y2, color, thick_);

        // Nhãn "PERSON 82%" ngay trên khung; sát mép trên thì đặt vào trong khung
        const std::string text = (d.label.empty() ? "#" + std::to_string(d.classId) : d.label) + " " +
                                 std::to_string(static_cast<int>(std::lround(d.score * 100))) + "%";
        const int ly = y1 - th >= 0 ? y1 - th : y1;
        painter.label(x1, ly, text, textScale_, 0xFFFFFF, color);
    }

    // "FPS 25  NPU 16" ở góc trên phải (góc trái đã có đồng hồ của camera), chữ trắng nền đen
    if (!info.empty())
        painter.label(o.width - image::Nv12Painter::labelWidth(info, textScale_), 0, info, textScale_,
                      0xFFFFFF, 0x000000);
}

bool StreamOutput::push(const image::ImageView& nv12, int64_t ptsNs,
                        const std::vector<detect::Detection>& dets, const std::vector<Zone>& zones,
                        const std::string& info) {
    const auto t0 = std::chrono::steady_clock::now();
    if (!rga_.process(nv12)) return false;

    // CPU vẽ lên dma-buf RGA vừa ghi: đồng bộ cache trước và sau
    if (!dets.empty() || !zones.empty() || !info.empty()) {
        rga_.buffer().beginCpuAccess(true);
        draw(dets, zones, info);
        rga_.buffer().endCpuAccess(true);
    }

    // Server vừa nối (lại) → xin IDR ngay để người xem không phải chờ hết GOP
    if (pub_.wantKeyframe()) enc_.requestKeyframe();

    const image::DmaBuffer& b = rga_.buffer();
    const bool ok = enc_.encode(b.fd(), b.size(), ptsNs,
                                [this](const uint8_t* data, size_t size, bool key, int64_t) {
                                    pub_.push(data, size, key);
                                    bytes_ += size;
                                });
    frames_++;
    us_ += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    return ok;
}

}  // namespace pipeline
