// =============================================================================
// camera_pipeline.cpp - Tạo các luồng của một camera, in thống kê mỗi giây
// =============================================================================

#include "pipeline/camera_pipeline.hpp"

#include <algorithm>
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

// Điểm (x, y) có nằm trong đa giác không (đếm số cạnh tia ngang cắt qua)
bool inside(const std::vector<std::pair<float, float>>& poly, float x, float y) {
    bool in = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const auto [xi, yi] = poly[i];
        const auto [xj, yj] = poly[j];
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) in = !in;
    }
    return in;
}

// Hai đoạn thẳng AB và CD có cắt nhau không (kể cả chạm)
bool segmentsCross(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy) {
    auto side = [](float px, float py, float qx, float qy, float rx, float ry) {
        const float v = (qx - px) * (ry - py) - (qy - py) * (rx - px);
        return (v > 0) - (v < 0);
    };
    const int d1 = side(cx, cy, dx, dy, ax, ay), d2 = side(cx, cy, dx, dy, bx, by);
    const int d3 = side(ax, ay, bx, by, cx, cy), d4 = side(ax, ay, bx, by, dx, dy);
    if (d1 * d2 < 0 && d3 * d4 < 0) return true;
    auto onSeg = [](float px, float py, float qx, float qy, float rx, float ry) {   // r nằm trên đoạn pq
        return std::min(px, qx) <= rx && rx <= std::max(px, qx) && std::min(py, qy) <= ry && ry <= std::max(py, qy);
    };
    return (d1 == 0 && onSeg(cx, cy, dx, dy, ax, ay)) || (d2 == 0 && onSeg(cx, cy, dx, dy, bx, by)) ||
           (d3 == 0 && onSeg(ax, ay, bx, by, cx, cy)) || (d4 == 0 && onSeg(ax, ay, bx, by, dx, dy));
}

// Khung (x1,y1)-(x2,y2) có chạm đa giác không: góc khung trong vùng, đỉnh vùng trong khung, hoặc cạnh cắt nhau
bool boxTouches(const std::vector<std::pair<float, float>>& poly, float x1, float y1, float x2, float y2) {
    if (inside(poly, x1, y1) || inside(poly, x2, y1) || inside(poly, x1, y2) || inside(poly, x2, y2)) return true;
    const float bx[4] = {x1, x2, x2, x1}, by[4] = {y1, y1, y2, y2};
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const auto [px, py] = poly[i];
        const auto [qx, qy] = poly[j];
        if (px >= x1 && px <= x2 && py >= y1 && py <= y2) return true;
        for (int k = 0; k < 4; ++k)
            if (segmentsCross(px, py, qx, qy, bx[k], by[k], bx[(k + 1) % 4], by[(k + 1) % 4])) return true;
    }
    return false;
}

// Vật thể có "vào vùng" theo kiểu tính của vùng không. Tọa độ khung đổi về 0..1.
bool inZone(const camera::ZoneConfig& z, const detect::Detection& d, int srcW, int srcH) {
    const float x1 = d.x1 / srcW, y1 = d.y1 / srcH, x2 = d.x2 / srcW, y2 = d.y2 / srcH;
    if (z.rule == "touch") return boxTouches(z.points, x1, y1, x2, y2);
    if (z.rule == "center") return inside(z.points, (x1 + x2) / 2, (y1 + y2) / 2);
    return inside(z.points, (x1 + x2) / 2, y2);   // foot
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
    setZones(cfg_.zones, cfg_.zonesOnly);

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
    src_->start([this](camera::EncodedFrame&& f) {
        frames_++;
        bytes_ += f.data.size();
        if (f.keyframe) keyframes_++;
        worker_->submit(std::move(f));   // chuyển vào hàng đợi (không copy), không chặn
    });
}

// Luồng NPU: lưu kết quả cho luồng giải mã vẽ, và vẽ lên preview
void CameraPipeline::onResult(const DetectWorker::Result& raw) {
    // Kiểm tra vùng trước; bật "chỉ trong vùng" thì từ đây chỉ còn vật thể trong vùng
    // (không vẽ, không ghi "phát hiện" cho vật thể ngoài vùng)
    DetectWorker::Result kept;
    const bool only = checkZones(raw, &kept.dets);
    const DetectWorker::Result* rp = &raw;
    if (only) {
        kept.srcW = raw.srcW;
        kept.srcH = raw.srcH;
        rp = &kept;
    }
    const DetectWorker::Result& res = *rp;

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

void CameraPipeline::setZones(std::vector<camera::ZoneConfig> zones, bool zonesOnly) {
    std::lock_guard<std::mutex> lk(zoneMu_);
    zonesOnly_ = zonesOnly;
    zones_.clear();
    for (auto& z : zones)
        if (z.enabled) zones_.push_back({std::move(z)});
}

// Luồng NPU: vùng nào có vật thể (theo kiểu tính của từng vùng).
// Vùng trống → có vật thể: báo 1 lần. Hết vật thể ≥ kEventGap mới coi là trống lại
// (tránh báo liên tục khi model lúc thấy lúc không).
// inZones: các vật thể vào ít nhất một vùng. Trả về true nếu camera bật "chỉ trong vùng".
bool CameraPipeline::checkZones(const DetectWorker::Result& res, std::vector<detect::Detection>* inZones) {
    if (res.srcW <= 0 || res.srcH <= 0) return false;
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(zoneMu_);
    std::vector<bool> hit(res.dets.size(), false);
    for (auto& z : zones_) {
        const detect::Detection* best = nullptr;
        for (size_t i = 0; i < res.dets.size(); ++i) {
            const auto& d = res.dets[i];
            const std::string label = d.label.empty() ? "#" + std::to_string(d.classId) : d.label;
            if (!z.cfg.classes.empty() &&
                std::find(z.cfg.classes.begin(), z.cfg.classes.end(), label) == z.cfg.classes.end())
                continue;
            if (!inZone(z.cfg, d, res.srcW, res.srcH)) continue;
            hit[i] = true;
            if (!best || d.score > best->score) best = &d;
        }
        if (best) {
            z.lastIn = now;
            if (z.alert) continue;
            z.alert = true;
            const std::string label = best->label.empty() ? "#" + std::to_string(best->classId) : best->label;
            camera::logLine("[" + cfg_.name + "] vào vùng " + z.cfg.name + ": " + label + " " +
                            std::to_string(static_cast<int>(std::lround(best->score * 100))) + "%");
            if (opt_.onZone) opt_.onZone(cfg_.name, z.cfg.name, label, best->score);
        } else if (z.alert && now - z.lastIn >= kEventGap) {
            z.alert = false;
        }
    }
    for (size_t i = 0; i < res.dets.size(); ++i)
        if (hit[i]) inZones->push_back(res.dets[i]);
    return zonesOnly_ && !zones_.empty();
}

// Luồng giải mã: mỗi khung NV12 từ MPP → RGA → NPU + preview + phát lại
void CameraPipeline::onDecoded(const decode::DecodedFrame& d) {
    decoded_++;
    srcW_ = d.width;
    srcH_ = d.height;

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

    // Phát lại: giao ảnh + kết quả nhận diện GẦN NHẤT (NPU chạy song song nên có thể trễ 1-2 khung)
    // cho luồng mã hóa. Chỉ tốn RGA chép ảnh (~2-3 ms), không chờ mã hóa.
    if (stream_) {
        std::vector<detect::Detection> dets;
        {
            std::lock_guard<std::mutex> lk(detMu_);
            dets = lastDets_;
        }
        std::vector<StreamOutput::Zone> zones;   // chép ra (vài điểm / vùng) để không giữ khoá lúc mã hóa
        {
            std::lock_guard<std::mutex> lk(zoneMu_);
            for (const auto& z : zones_) zones.push_back({z.cfg.name, z.cfg.points, z.alert});
        }
        const std::string info = "FPS " + std::to_string(outFps_.load()) +
                                 (detector_ ? "  NPU " + std::to_string(npuFps_.load()) : "");
        stream_->submit(v, d.ptsNs, std::move(dets), std::move(zones), info);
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
    s.srcW = srcW_;
    s.srcH = srcH_;
    {
        std::lock_guard<std::mutex> lk(zoneMu_);
        for (const auto& z : zones_)
            if (z.alert) s.alerts.push_back(z.cfg.name);
    }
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
        const uint64_t replaced = stream_->takeReplaced();
        s.streaming = stream_->connected();
        outFps_ = s.outFps;
        // thay = ảnh chờ phát bị ảnh mới ghi đè vì bộ mã hóa chưa kịp lấy
        camera::logLine("[" + name + "]   out=" + std::to_string(s.outFps) + " fps  " + avgMs(us, s.outFps) +
                        " ms  thay=" + std::to_string(replaced) + "  " + std::to_string(s.outKbit) + " kbit/s  " +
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
