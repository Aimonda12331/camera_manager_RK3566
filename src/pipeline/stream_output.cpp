// =============================================================================
// stream_output.cpp - RGA (luồng giải mã) → vẽ → mã hóa → phát (luồng mã hóa)
// =============================================================================

#include "pipeline/stream_output.hpp"

#include <algorithm>
#include <cmath>

#include "camera/log.hpp"
#include "detect/postprocess.hpp"
#include "image/nv12_painter.hpp"

namespace pipeline {

namespace {

using Clock = std::chrono::steady_clock;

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

uint64_t usSince(Clock::time_point t0) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count());
}

}  // namespace

std::array<StreamOutput::Slot, StreamOutput::kSlots> StreamOutput::makeSlots(const camera::StreamConfig& cfg) {
    std::array<Slot, kSlots> s;
    // Letterbox (đệm đen) để không méo hình nếu tỉ lệ khác camera; cùng tỉ lệ thì không có đệm
    for (auto& x : s)
        x.rga = std::make_unique<image::RgaResizer>(cfg.width, cfg.height, image::PixelFormat::NV12,
                                                    image::Fit::Letterbox, 16);
    return s;
}

StreamOutput::StreamOutput(const std::string& name, const camera::StreamConfig& cfg, const std::string& url)
    : name_(name),
      url_(url),
      slots_(makeSlots(cfg)),
      enc_(encoderConfig(cfg, slots_[0].rga->output())),
      pub_(url),
      thick_(std::max(2, cfg.height / 240)),       // 720p: 3 điểm ảnh
      textScale_(std::max(1, cfg.height / 240)),   // 720p: chữ cao 27 điểm ảnh
      interval_(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / cfg.fps))) {
    camera::logLine("[" + name_ + "] phát lại " + std::to_string(cfg.width) + "x" +
                    std::to_string(cfg.height) + "@" + std::to_string(cfg.fps) + " → " + url_);
    thread_ = std::thread(&StreamOutput::run, this);
}

StreamOutput::~StreamOutput() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool StreamOutput::submit(const image::ImageView& nv12, int64_t ptsNs, std::vector<detect::Detection> dets,
                          std::vector<Zone> zones, std::string info) {
    // Giới hạn fps: mỗi khung nhận được đẩy lượt sau thêm đúng 1/fps. Cho sớm tới nửa
    // khoảng: khung camera đến lệch vài ms (30 fps lúc 32 ms, lúc 35 ms) vẫn đủ 30 fps.
    // Lâu không có khung thì không "nợ" lượt (tối đa nhận dồn 1 khung).
    const auto now = Clock::now();
    if (now + interval_ / 2 < next_) return false;
    next_ = std::max(next_, now - interval_) + interval_;

    // Chọn slot để ghi: slot không đang mã hóa và không đang chờ. Hết slot trống
    // (đủ ảnh chờ) thì rút ảnh chờ cũ nhất ra ghi đè - rút trước, để luồng mã hóa
    // không lấy đúng slot đang bị ghi.
    int idx = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (static_cast<int>(pending_.size()) >= kSlots - 1) {
            idx = pending_.front();
            pending_.pop_front();
            ++replaced_;
        } else {
            auto busy = [&](int i) {
                return i == reading_ || std::find(pending_.begin(), pending_.end(), i) != pending_.end();
            };
            while (busy(idx)) ++idx;   // kSlots - 1 slot bận nhiều nhất → luôn còn 1
        }
    }

    // RGA ghi ngoài khóa: slot này chỉ luồng giải mã đụng tới cho tới khi publish
    Slot& s = slots_[idx];
    const auto t0 = Clock::now();
    if (!s.rga->process(nv12)) return false;
    s.rgaUs = usSince(t0);
    s.ptsNs = ptsNs;
    s.dets = std::move(dets);
    s.zones = std::move(zones);
    s.info = std::move(info);

    {
        std::lock_guard<std::mutex> lk(mu_);
        pending_.push_back(idx);
    }
    cv_.notify_one();
    return true;
}

void StreamOutput::run() {
    for (;;) {
        int idx;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] { return stop_ || !pending_.empty(); });
            if (stop_) return;
            idx = pending_.front();   // ảnh chờ cũ nhất trước: phát đúng thứ tự
            pending_.pop_front();
            reading_ = idx;           // submit() không ghi vào slot này nữa
        }

        const Slot& s = slots_[idx];
        const auto t0 = Clock::now();

        // CPU vẽ lên dma-buf RGA vừa ghi: đồng bộ cache trước và sau
        if (!s.dets.empty() || !s.zones.empty() || !s.info.empty()) {
            s.rga->buffer().beginCpuAccess(true);
            draw(s);
            s.rga->buffer().endCpuAccess(true);
        }

        // Server vừa nối (lại) → xin IDR ngay để người xem không phải chờ hết GOP
        if (pub_.wantKeyframe()) enc_.requestKeyframe();

        const image::DmaBuffer& b = s.rga->buffer();
        enc_.encode(b.fd(), b.size(), s.ptsNs, [this](const uint8_t* data, size_t size, bool key, int64_t) {
            pub_.push(data, size, key);
            bytes_ += size;
        });
        frames_++;
        us_ += s.rgaUs + usSince(t0);

        std::lock_guard<std::mutex> lk(mu_);
        reading_ = -1;
    }
}

void StreamOutput::draw(const Slot& s) {
    const image::RgaResizer& rga = *s.rga;
    const image::ImageView o = rga.output();
    const image::DmaBuffer& b = rga.buffer();
    image::Nv12Painter painter(b.data(), o.width, o.height, o.wstride, o.hstride);

    // Tọa độ ảnh gốc → video phát: theo vùng ảnh RGA đã đặt trong khung (giống InputMapping, ngược lại)
    const float sx = static_cast<float>(rga.rectW()) / rga.srcWidth();
    const float sy = static_cast<float>(rga.rectH()) / rga.srcHeight();
    const int ox = rga.rectX(), oy = rga.rectY();
    const int th = image::Nv12Painter::labelHeight(textScale_);

    // Vùng cảnh báo vẽ trước (nằm dưới khung vật thể): vàng = trống, đỏ = có vật thể
    for (const auto& z : s.zones) {
        const uint32_t color = z.alert ? 0xE01B24 : 0xF5C211;
        auto px = [&](const std::pair<float, float>& p) {
            return std::pair<int, int>{ox + static_cast<int>(p.first * rga.rectW()),
                                       oy + static_cast<int>(p.second * rga.rectH())};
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

    for (const auto& d : s.dets) {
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
    if (!s.info.empty())
        painter.label(o.width - image::Nv12Painter::labelWidth(s.info, textScale_), 0, s.info, textScale_,
                      0xFFFFFF, 0x000000);
}

}  // namespace pipeline
