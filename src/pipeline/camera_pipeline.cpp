// =============================================================================
// camera_pipeline.cpp - Tạo các luồng của một camera, in thống kê mỗi giây
// =============================================================================

#include "pipeline/camera_pipeline.hpp"

#include <cmath>
#include <cstdio>
#include <exception>
#include <map>
#include <set>

#include "camera/log.hpp"
#include "detect/postprocess.hpp"

namespace pipeline {

namespace {

constexpr int kPreviewW = 640, kPreviewH = 360;

// "person:2 car:1" từ danh sách vật thể
std::string summarize(const std::vector<detect::Detection>& dets) {
    std::map<std::string, int> count;
    for (const auto& d : dets) count[d.label.empty() ? "#" + std::to_string(d.classId) : d.label]++;
    std::string s;
    for (const auto& kv : count) s += (s.empty() ? "" : " ") + kv.first + ":" + std::to_string(kv.second);
    return s.empty() ? "-" : s;
}

// Trung bình ms, 1 chữ số thập phân
std::string avgMs(uint64_t us, uint64_t n) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%.1f", n ? us / 1000.0 / n : 0.0);
    return buf;
}

}  // namespace

CameraPipeline::CameraPipeline(const camera::CameraConfig& cfg, std::unique_ptr<detect::Detector> detector,
                               const std::string& streamUrl, const Options& opt)
    : cfg_(cfg), opt_(opt) {
    const std::string& name = cfg_.name;

    // Ảnh preview (RGA ~7 ms/khung) chỉ tạo khi có cửa sổ X11, không bật thì không tốn gì
    if (opt_.preview) {
        try {   // preview lỗi thì vẫn chạy camera bình thường
            toPreview_ = std::make_unique<image::RgaResizer>(
                kPreviewW, kPreviewH, image::PixelFormat::BGRX8888, image::Fit::Stretch);
            preview_ = std::make_unique<display::X11Preview>(
                name, kPreviewW, kPreviewH,
                opt_.previewSink.empty() ? display::X11Preview::defaultSink() : opt_.previewSink);
        } catch (const std::exception& e) {
            camera::logLine("[" + name + "] " + e.what(), true);
            preview_.reset();
            toPreview_.reset();
        }
    }

    // ----- Luồng NPU (nếu camera có model) -----
    if (detector) {
        try {
            detector_ = std::make_unique<DetectWorker>(
                name, std::move(detector), [this](const DetectWorker::Result& r) { onResult(r); });
        } catch (const std::exception& e) {
            camera::logLine("[" + name + "] nhận diện lỗi: " + e.what() + " → chạy không nhận diện", true);
        }
    }

    // ----- Phát lại (nếu camera có 'stream') -----
    if (!streamUrl.empty()) {
        try {
            stream_ = std::make_unique<StreamOutput>(name, cfg_.stream, streamUrl);
        } catch (const std::exception& e) {
            camera::logLine("[" + name + "] phát lại lỗi: " + e.what() + " → chạy không phát", true);
        }
    }

    // ----- Luồng giải mã: lỗi thì ném ra ngoài (camera không chạy được) -----
    worker_ = std::make_unique<DecodeWorker>(name, cfg_.codec,
                                             [this](const decode::DecodedFrame& d) { onDecoded(d); });

    // ----- Luồng nhận: chỉ đếm + chuyển khung nén sang luồng giải mã -----
    // start() luôn thành công: camera tắt lúc đầu thì source tự thử lại.
    src_ = std::make_unique<camera::RtspSource>(cfg_);
    src_->start([this](const camera::EncodedFrame& f) {
        frames_++;
        bytes_ += f.data.size();
        if (f.keyframe) keyframes_++;
        worker_->submit(f);   // copy vào hàng đợi, không chặn
    });
}

// Luồng NPU: lưu kết quả cho luồng giải mã vẽ, và vẽ lên preview
void CameraPipeline::onResult(const DetectWorker::Result& res) {
    // Vẽ lên preview: đổi tọa độ ảnh gốc → ảnh preview 640x360 (kéo giãn)
    if (preview_ && res.srcW > 0 && res.srcH > 0) {
        const float sx = static_cast<float>(kPreviewW) / res.srcW;
        const float sy = static_cast<float>(kPreviewH) / res.srcH;
        std::vector<display::X11Preview::Box> boxes;
        for (const auto& d : res.dets)
            boxes.push_back({static_cast<int>(d.x1 * sx), static_cast<int>(d.y1 * sy),
                             static_cast<int>(d.x2 * sx), static_cast<int>(d.y2 * sy),
                             detect::classColor(d.classId)});
        preview_->setBoxes(std::move(boxes));
    }

    // Sự kiện cho khung log: một lớp vừa xuất hiện (vắng ≥ kEventGap rồi mới thấy lại)
    const auto now = std::chrono::steady_clock::now();
    std::set<std::string> present;
    for (const auto& d : res.dets) {
        const std::string label = d.label.empty() ? "#" + std::to_string(d.classId) : d.label;
        if (!present.insert(label).second) continue;   // mỗi lớp báo 1 lần / kết quả
        auto it = lastSeen_.find(label);
        if (it == lastSeen_.end() || now - it->second >= kEventGap) {
            camera::logLine("[" + cfg_.name + "] phát hiện " + label + " " +
                            std::to_string(static_cast<int>(std::lround(d.score * 100))) + "%");
            if (opt_.onDetect) opt_.onDetect(cfg_.name, label, d.score);
        }
    }
    for (const auto& label : present) lastSeen_[label] = now;

    std::lock_guard<std::mutex> lk(detMu_);
    lastDets_ = res.dets;
}

// Luồng giải mã: mỗi khung NV12 từ MPP → RGA → NPU + preview + phát lại
void CameraPipeline::onDecoded(const decode::DecodedFrame& d) {
    decoded_++;

    // Mô tả buffer NV12 của MPP cho RGA (zero-copy: chỉ truyền fd)
    image::ImageView v;
    v.fd      = d.fd;
    v.width   = d.width;
    v.height  = d.height;
    v.wstride = d.horStride;   // NV12: 1 byte/điểm ở mặt Y → stride byte = stride điểm ảnh
    v.hstride = d.verStride;
    v.format  = image::PixelFormat::NV12;

    // Ảnh vào model: RGA ngay tại đây (vài ms), NPU chạy ở luồng riêng, không chờ
    double ms = 0;
    bool okDet = true;
    if (detector_) {
        okDet = detector_->submit(v);
        ms += detector_->lastRgaMs();
    }
    // Ảnh preview: chỉ khi cửa sổ còn mở (đóng cửa sổ thì thôi resize)
    const bool wantPrev = preview_ && preview_->alive();
    bool okPrev = false;
    if (wantPrev) {
        okPrev = toPreview_->process(v);
        ms += toPreview_->lastMs();
    }
    if ((detector_ || wantPrev) && okDet && (okPrev || !wantPrev)) {
        rgaUs_ += static_cast<uint64_t>(ms * 1000);
        rgaCount_++;
    }

    // Đưa ảnh BGRX 640x360 lên cửa sổ. CPU đọc dma-buf RGA vừa ghi →
    // phải đồng bộ cache trước (beginCpuAccess) rồi mới copy.
    if (okPrev) {
        const image::DmaBuffer& b = toPreview_->buffer();
        const image::ImageView o = toPreview_->output();
        b.beginCpuAccess();
        preview_->push(b.data(), o.wstride * image::bytesPerPixel(o.format));
        b.endCpuAccess();
    }

    // Phát lại: vẽ kết quả nhận diện GẦN NHẤT (NPU chạy song song nên có thể trễ 1-2 khung)
    if (stream_) {
        std::vector<detect::Detection> dets;
        {
            std::lock_guard<std::mutex> lk(detMu_);
            dets = lastDets_;
        }
        const std::string info = "FPS " + std::to_string(outFps_.load()) +
                                 (detector_ ? "  NPU " + std::to_string(npuFps_.load()) : "");
        stream_->push(v, d.ptsNs, dets, info);
    }

    if (snapshotDone_) return;
    snapshotDone_ = true;
    camera::logLine("[" + cfg_.name + "] khung đầu tiên: " +
                    std::to_string(d.width) + "x" + std::to_string(d.height) +
                    " NV12 fd=" + std::to_string(d.fd) +
                    (okPrev ? "  RGA preview " + std::to_string(toPreview_->lastMs()) + " ms" : "") +
                    (detector_ ? "  RGA model " + std::to_string(detector_->lastRgaMs()) + " ms" : ""));
    if (!opt_.snapshotDir.empty()) saveSnapshot(d);
}

// Lưu khung đầu tiên: ảnh gốc NV12 + ảnh preview + ảnh vào model, để kiểm tra bằng mắt
void CameraPipeline::saveSnapshot(const decode::DecodedFrame& d) {
    const std::string& name = cfg_.name;
    const std::string base = opt_.snapshotDir + "/" + name;
    const std::string src = base + "_" + std::to_string(d.width) + "x" + std::to_string(d.height) + ".nv12";
    if (decode::writeNv12(d, src)) camera::logLine("[" + name + "] đã lưu " + src);

    const std::string p = base + "_preview_" + std::to_string(kPreviewW) + "x" + std::to_string(kPreviewH) + ".bgrx";
    if (toPreview_ && toPreview_->writeRaw(p)) camera::logLine("[" + name + "] đã lưu " + p);

    if (detector_) {
        const detect::InputSpec in = detector_->detector().input();
        const std::string y = base + "_model_" + std::to_string(in.width) + "x" + std::to_string(in.height) + ".rgb";
        if (detector_->writeLastInput(y)) camera::logLine("[" + name + "] đã lưu " + y);
    }
}

void CameraPipeline::tick() {
    Stats s;
    const std::string& name = cfg_.name;

    // exchange(0): lấy giá trị đếm được trong 1 giây vừa qua và reset về 0
    // trong một thao tác, không lỡ khung nào do luồng khác đang cộng song song
    s.pkt  = frames_.exchange(0);
    s.key  = keyframes_.exchange(0);
    s.kbit = bytes_.exchange(0) * 8 / 1000;
    s.dec  = decoded_.exchange(0);
    const uint64_t rgaUs = rgaUs_.exchange(0);
    const uint64_t rgaN  = rgaCount_.exchange(0);
    s.rgaMs = rgaN ? rgaUs / 1000.0 / rgaN : 0.0;
    s.drop = worker_->takeDropped();
    s.qMax = worker_->takeMaxDepth();
    s.online = src_->connected();
    s.reconnects = src_->reconnects();
    // online = đang nhận khung; OFFLINE = đang chờ / đang kết nối lại
    // pkt  = số gói nén nhận được / giây (có thể gồm cả gói chỉ chứa SEI)
    // dec  = số khung giải mã ra ảnh / giây = fps THẬT của camera
    // rga  = ms RGA trung bình / khung (preview + ảnh vào model)
    // q    = số khung nhiều nhất đang chờ trong hàng đợi giải mã (0-3 là theo kịp)
    // drop = số khung nén bị bỏ vì luồng giải mã không theo kịp
    camera::logLine("[" + name + "] " + (s.online ? "online " : "OFFLINE ") +
                    "pkt=" + std::to_string(s.pkt) + "  dec=" + std::to_string(s.dec) + " fps  " +
                    "rga=" + avgMs(rgaUs, rgaN) + " ms  q=" + std::to_string(s.qMax) +
                    " drop=" + std::to_string(s.drop) + "  " +
                    std::to_string(s.kbit) + " kbit/s  key=" + std::to_string(s.key) +
                    "  reconnect=" + std::to_string(s.reconnects), false, false);

    // npu = số lần nhận diện / giây, ms trung bình mỗi lần, skip = ảnh bị thay
    // trước khi NPU kịp lấy (NPU chậm hơn camera), rồi các vật thể thấy lần gần nhất
    if (detector_) {
        s.hasNpu = true;
        s.npuFps = detector_->takeDone();
        const uint64_t us = detector_->takeNpuUs();
        s.npuSkip = detector_->takeDropped();
        s.npuMs = s.npuFps ? us / 1000.0 / s.npuFps : 0.0;
        npuFps_ = s.npuFps;
        {
            std::lock_guard<std::mutex> lk(detMu_);
            s.seen = summarize(lastDets_);
        }
        camera::logLine("[" + name + "]   npu=" + std::to_string(s.npuFps) + " fps  " +
                        avgMs(us, s.npuFps) + " ms  skip=" + std::to_string(s.npuSkip) + "  thấy: " + s.seen, false, false);
    }

    // out = số khung phát / giây, ms mỗi khung (RGA + vẽ + mã hóa), bitrate thật
    if (stream_) {
        s.hasStream = true;
        s.outFps = stream_->takeFrames();
        const uint64_t us = stream_->takeUs();
        s.outKbit = stream_->takeBytes() * 8 / 1000;
        s.outMs = s.outFps ? us / 1000.0 / s.outFps : 0.0;
        s.streaming = stream_->connected();
        outFps_ = s.outFps;
        camera::logLine("[" + name + "]   out=" + std::to_string(s.outFps) + " fps  " + avgMs(us, s.outFps) +
                        " ms  " + std::to_string(s.outKbit) + " kbit/s  " +
                        (s.streaming ? "đang phát " + stream_->url() : "chưa nối được server"), false, false);
    }

    std::lock_guard<std::mutex> lk(statsMu_);
    stats_ = std::move(s);
}

CameraPipeline::Stats CameraPipeline::stats() const {
    std::lock_guard<std::mutex> lk(statsMu_);
    return stats_;
}

}  // namespace pipeline
