#pragma once

// =============================================================================
// detect_worker.hpp - Luồng NPU riêng cho mỗi camera, luôn lấy ẢNH MỚI NHẤT
//
//   luồng giải mã                              luồng NPU (DetectWorker)
//   ─────────────                              ────────────────────────────────
//   NV12 ──submit()──► RGA → buffer trống ──► "ô mới nhất" ──► Detector::detect()
//                      (không chờ NPU)        (ghi đè ảnh cũ        │
//                                               chưa xử lý)         ▼
//                                                           onResult(Result)
//
// 3 buffer quay vòng (triple buffering): luôn có 1 buffer trống để RGA ghi,
// 1 buffer "mới nhất" đang chờ, 1 buffer NPU đang đọc. RGA không bao giờ ghi
// lên ảnh NPU đang đọc, và luồng giải mã không bao giờ phải chờ NPU.
//
// NPU chậm hơn camera → ảnh chưa kịp xử lý bị ghi đè (đếm vào dropped). Vì bỏ
// ảnh ĐÃ giải mã nên không ảnh hưởng tới việc giải mã các khung sau.
//
// Không biết loại model: chỉ dùng giao diện detect::Detector.
// =============================================================================

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "detect/detector.hpp"
#include "image/rga_resizer.hpp"

namespace pipeline {

class DetectWorker {
public:
    struct Result {
        std::vector<detect::Detection> dets;   // tọa độ ảnh gốc
        int64_t ptsNs = -1;                    // pts của khung đã nhận diện
        int srcW = 0, srcH = 0;                // kích thước ảnh gốc
        double npuMs = 0;                      // thời gian detect() (NPU + hậu xử lý)
    };
    using ResultCallback = std::function<void(const Result&)>;

    // detector: model dành riêng cho worker này (dùng createDetector() hoặc clone()).
    // onResult: gọi trên LUỒNG NPU sau mỗi lần nhận diện.
    DetectWorker(std::string name, std::unique_ptr<detect::Detector> detector, ResultCallback onResult);
    ~DetectWorker();   // = stop()

    DetectWorker(const DetectWorker&) = delete;
    DetectWorker& operator=(const DetectWorker&) = delete;

    // Gọi từ luồng giải mã (chỉ MỘT luồng). RGA ảnh NV12 thành ảnh vào model rồi
    // đặt vào ô mới nhất. Không chờ NPU. false nếu RGA lỗi.
    bool submit(const image::ImageView& nv12, int64_t ptsNs);

    // Ghi ảnh vào model vừa submit() ra file (gọi trên luồng giải mã, sau submit)
    bool writeLastInput(const std::string& path) const;

    void stop();

    const detect::Detector& detector() const { return *det_; }
    double lastRgaMs() const { return lastRgaMs_; }   // chỉ đọc trên luồng giải mã

    // Thống kê, gọi từ luồng nào cũng được
    uint64_t takeDropped() { return dropped_.exchange(0); }   // ảnh bị ghi đè trước khi NPU lấy
    uint64_t takeDone() { return done_.exchange(0); }         // số lần NPU chạy xong
    uint64_t takeNpuUs() { return npuUs_.exchange(0); }       // tổng µs của các lần đó

private:
    static constexpr int kSlots = 3;

    void run();

    std::string name_;
    std::unique_ptr<detect::Detector> det_;   // chỉ dùng trên luồng NPU
    ResultCallback onResult_;

    std::array<std::unique_ptr<image::RgaResizer>, kSlots> slots_;
    std::array<int64_t, kSlots> pts_{};
    int lastWritten_ = -1;     // slot submit() ghi gần nhất (chỉ luồng giải mã dùng)
    double lastRgaMs_ = 0;

    std::mutex mu_;
    std::condition_variable cv_;
    int latest_ = -1;          // slot đã ghi xong, đang chờ NPU (-1 = không có)
    int reading_ = -1;         // slot NPU đang đọc (-1 = không có)
    bool stop_ = false;

    std::atomic<uint64_t> dropped_{0}, done_{0}, npuUs_{0};

    std::thread thread_;       // khai báo CUỐI: tạo khi mọi thứ trên đã sẵn sàng
};

}  // namespace pipeline
