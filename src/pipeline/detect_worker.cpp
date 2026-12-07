// =============================================================================
// detect_worker.cpp - 3 buffer quay vòng + luồng NPU
// =============================================================================

#include "pipeline/detect_worker.hpp"

#include <chrono>
#include <stdexcept>
#include <utility>

#include "camera/log.hpp"

namespace pipeline {

DetectWorker::DetectWorker(std::string name, std::unique_ptr<detect::Detector> detector,
                           ResultCallback onResult)
    : name_(std::move(name)), det_(std::move(detector)), onResult_(std::move(onResult)) {
    const detect::InputSpec in = det_->input();

    // Mỗi slot là 1 RgaResizer (có dma-buf riêng) đúng kích thước model cần
    for (auto& s : slots_) s = std::make_unique<image::RgaResizer>(in.width, in.height, in.format, in.fit);

    // NPU đọc ảnh liền mạch, không có đệm cuối dòng → stride phải bằng width.
    // RgaResizer căn stride 16 điểm ảnh: model rộng 640, 416, 320... đều thỏa.
    const image::ImageView o = slots_[0]->output();
    if (o.wstride != in.width)
        throw std::runtime_error("model rộng " + std::to_string(in.width) +
                                 " không chia hết cho 16, chưa hỗ trợ");

    camera::logLine("[" + name_ + "] nhận diện: model '" + det_->config().name + "' (" +
                    det_->config().type + ") ảnh vào " + std::to_string(in.width) + "x" +
                    std::to_string(in.height));
    thread_ = std::thread(&DetectWorker::run, this);
}

DetectWorker::~DetectWorker() { stop(); }

void DetectWorker::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool DetectWorker::submit(const image::ImageView& nv12, int64_t ptsNs) {
    // Chọn slot trống: không phải ảnh đang chờ, không phải ảnh NPU đang đọc.
    // Có 3 slot nên luôn còn ít nhất 1.
    int idx = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        while (idx == latest_ || idx == reading_) ++idx;
    }

    // RGA ghi ngoài khóa: slot này chỉ luồng giải mã đụng tới cho tới khi publish
    if (!slots_[idx]->process(nv12)) return false;
    lastRgaMs_ = slots_[idx]->lastMs();
    pts_[idx] = ptsNs;
    lastWritten_ = idx;

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (latest_ != -1) ++dropped_;   // ảnh cũ chưa kịp nhận diện → bị thay
        latest_ = idx;
    }
    cv_.notify_one();
    return true;
}

bool DetectWorker::writeLastInput(const std::string& path) const {
    return lastWritten_ >= 0 && slots_[lastWritten_]->writeRaw(path);
}

void DetectWorker::run() {
    for (;;) {
        int idx;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] { return stop_ || latest_ != -1; });
            if (stop_) return;
            idx = latest_;     // lấy ảnh mới nhất, ô trống lại
            latest_ = -1;
            reading_ = idx;    // đánh dấu: submit() không được ghi vào slot này
        }

        const image::RgaResizer& s = *slots_[idx];
        detect::InputMapping map;
        map.srcW = s.srcWidth();
        map.srcH = s.srcHeight();
        map.rectX = s.rectX();
        map.rectY = s.rectY();
        map.rectW = s.rectW();
        map.rectH = s.rectH();

        Result r;
        r.ptsNs = pts_[idx];
        r.srcW = map.srcW;
        r.srcH = map.srcH;
        auto t0 = std::chrono::steady_clock::now();
        r.dets = det_->detect(s.buffer(), map);
        r.npuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        {
            std::lock_guard<std::mutex> lk(mu_);
            reading_ = -1;
        }
        ++done_;
        npuUs_ += static_cast<uint64_t>(r.npuMs * 1000);
        if (onResult_) onResult_(r);
    }
}

}  // namespace pipeline
