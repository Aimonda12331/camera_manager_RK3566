// =============================================================================
// decode_worker.cpp - Hàng đợi khung nén + luồng giải mã MPP
// =============================================================================

#include "pipeline/decode_worker.hpp"

#include <chrono>
#include <utility>

#include "camera/log.hpp"

namespace pipeline {

DecodeWorker::DecodeWorker(std::string name, const std::string& codec, FrameCallback onFrame,
                           size_t queueCapacity)
    : name_(std::move(name)),
      dec_(codec),                     // ném lỗi ở đây thì chưa có luồng nào được tạo
      onFrame_(std::move(onFrame)),
      queue_(queueCapacity) {
    thread_ = std::thread(&DecodeWorker::run, this);
}

DecodeWorker::~DecodeWorker() { stop(); }

void DecodeWorker::stop() {
    queue_.close();                    // pop() trả về ngay → run() thoát vòng lặp
    if (thread_.joinable()) thread_.join();
}

bool DecodeWorker::submit(const camera::EncodedFrame& f) {
    // Đang chờ khung I: khung P không giải mã đúng được nữa (thiếu khung nó tham chiếu)
    if (waitKeyframe_) {
        if (!f.keyframe) {
            ++dropped_;
            return false;
        }
        waitKeyframe_ = false;
        camera::logLine("[" + name_ + "] có khung I, giải mã tiếp");
    }

    camera::EncodedFrame copy = f;     // vài chục KB / khung, copy nhanh
    if (!queue_.tryPush(std::move(copy))) {
        ++dropped_;
        if (!queue_.closed()) {
            waitKeyframe_ = true;
            camera::logLine("[" + name_ + "] luồng giải mã không theo kịp, "
                            "bỏ khung tới khung I kế tiếp", true);
        }
        return false;
    }
    return true;
}

void DecodeWorker::run() {
    while (!queue_.closed()) {
        // Chờ có khung (tối đa 100 ms rồi kiểm tra lại cờ đóng)
        auto f = queue_.pop(std::chrono::milliseconds(100));
        if (!f) continue;
        dec_.decode(f->data.data(), f->data.size(), f->ptsNs, onFrame_);
    }
}

}  // namespace pipeline
