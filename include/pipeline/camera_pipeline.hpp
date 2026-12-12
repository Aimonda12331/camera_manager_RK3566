#pragma once

// =============================================================================
// camera_pipeline.hpp - Toàn bộ các luồng của MỘT camera, tạo/hủy như một khối
//
//   luồng nhận    (src)      : RTSP → khung nén → worker->submit()          (không chặn)
//   luồng giải mã (worker)   : MPP → NV12 ─┬→ detector->submit() (RGA ảnh vào model, không chờ NPU)
//                                          ├→ RGA preview → cửa sổ X11 (nếu bật)
//                                          └→ stream: RGA → vẽ lastDets → H.264 → RTSP
//   luồng NPU     (detector) : ảnh mới nhất → Detector::detect() → lastDets
//
// Tạo = chạy ngay. Hủy = dừng hết các luồng theo đúng thứ tự (xem thứ tự thành viên).
// Nhờ vậy bật / tắt / đổi cấu hình từng camera không ảnh hưởng camera khác.
// =============================================================================

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "camera/camera_config.hpp"
#include "camera/rtsp_source.hpp"
#include "detect/detector.hpp"
#include "display/x11_preview.hpp"
#include "image/rga_resizer.hpp"
#include "pipeline/decode_worker.hpp"
#include "pipeline/detect_worker.hpp"
#include "pipeline/stream_output.hpp"

namespace pipeline {

class CameraPipeline {
public:
    struct Options {
        bool preview = false;           // mở cửa sổ X11
        std::string previewSink;        // rỗng = X11Preview::defaultSink()
        std::string snapshotDir;        // rỗng = không lưu khung đầu tiên
        // Gọi trên luồng NPU khi một lớp vừa xuất hiện (cùng lúc với dòng "phát hiện" trong log)
        std::function<void(const std::string& cam, const std::string& label, float score)> onDetect;
        // Gọi trên luồng NPU khi vật thể vừa vào một vùng cảnh báo đang trống
        std::function<void(const std::string& cam, const std::string& zone, const std::string& label, float score)>
            onZone;
    };

    // Số đo trong 1 giây gần nhất (cập nhật bởi tick())
    struct Stats {
        bool online = false;
        uint64_t pkt = 0, dec = 0, drop = 0, kbit = 0, key = 0;
        size_t qMax = 0;
        int reconnects = 0;
        double rgaMs = 0;
        bool hasNpu = false;
        uint64_t npuFps = 0, npuSkip = 0;
        double npuMs = 0;
        std::string seen = "-";         // "person:2 car:1"
        bool hasStream = false;
        uint64_t outFps = 0, outKbit = 0;
        double outMs = 0;
        bool streaming = false;
        int srcW = 0, srcH = 0;         // kích thước ảnh camera (0 = chưa có khung nào)
        std::vector<std::string> alerts;   // tên các vùng đang có vật thể
    };

    // detector: bản riêng cho camera này (clone()), nullptr = không nhận diện.
    // streamUrl: rỗng = không phát lại. Ném lỗi nếu không tạo được luồng giải mã.
    CameraPipeline(const camera::CameraConfig& cfg, std::unique_ptr<detect::Detector> detector,
                   const std::string& streamUrl, const Options& opt);

    CameraPipeline(const CameraPipeline&) = delete;
    CameraPipeline& operator=(const CameraPipeline&) = delete;

    // Gọi mỗi giây (một luồng duy nhất): lấy số đếm, in log, lưu vào stats()
    void tick();
    Stats stats() const;

    const camera::CameraConfig& config() const { return cfg_; }

    // Thay danh sách vùng cảnh báo lúc đang chạy (không khởi động lại camera).
    // zonesOnly: chỉ giữ vật thể trong vùng (ngoài vùng không vẽ, không ghi "phát hiện")
    void setZones(std::vector<camera::ZoneConfig> zones, bool zonesOnly);

private:
    void onDecoded(const decode::DecodedFrame& d);
    void onResult(const DetectWorker::Result& res);
    void saveSnapshot(const decode::DecodedFrame& d);
    bool checkZones(const DetectWorker::Result& res, std::vector<detect::Detection>* inZones);

    const camera::CameraConfig cfg_;
    const Options opt_;

    // Bộ đếm + kết quả: khai báo ĐẦU để sống lâu hơn mọi luồng bên dưới
    std::atomic<uint64_t> frames_{0}, keyframes_{0}, bytes_{0};   // khung nén nhận được
    std::atomic<uint64_t> decoded_{0};                            // khung đã giải mã ra NV12
    std::atomic<uint64_t> rgaUs_{0}, rgaCount_{0};                // tổng thời gian RGA (µs), số lần
    std::atomic<uint64_t> outFps_{0}, npuFps_{0};                 // số đo giây trước, vẽ lên stream
    bool snapshotDone_ = false;                                   // chỉ dùng trên luồng giải mã

    std::mutex detMu_;                                            // bảo vệ lastDets_
    std::vector<detect::Detection> lastDets_;                     // kết quả nhận diện gần nhất

    // Lần cuối thấy mỗi lớp (chỉ luồng NPU dùng), để ghi "phát hiện ..." khi lớp mới xuất hiện
    static constexpr std::chrono::seconds kEventGap{3};
    std::map<std::string, std::chrono::steady_clock::time_point> lastSeen_;

    // Vùng cảnh báo: web thay (setZones), luồng NPU kiểm tra, luồng giải mã vẽ → một mutex
    struct ZoneState {
        camera::ZoneConfig cfg;
        bool alert = false;                                  // đang có vật thể trong vùng
        std::chrono::steady_clock::time_point lastIn{};      // lần cuối thấy vật thể trong vùng
    };
    mutable std::mutex zoneMu_;
    std::vector<ZoneState> zones_;      // chỉ vùng đang bật
    bool zonesOnly_ = false;
    std::atomic<int> srcW_{0}, srcH_{0};

    mutable std::mutex statsMu_;                                  // bảo vệ stats_
    Stats stats_;

    // THỨ TỰ QUAN TRỌNG: thành viên bị hủy theo thứ tự NGƯỢC khai báo.
    //   src hủy đầu tiên    → luồng nhận dừng, không còn ai gọi worker->submit()
    //   worker hủy kế tiếp  → luồng giải mã dừng, không còn ai dùng stream, detector->submit(), preview
    //   stream hủy          → dừng luồng mã hóa, đóng kết nối RTSP
    //   detector hủy tiếp   → luồng NPU dừng, không còn ai ghi lastDets / setBoxes
    //   rồi mới tới preview, toPreview và các biến ở trên.
    std::unique_ptr<image::RgaResizer> toPreview_;    // NV12 → BGRX 640x360, chỉ có khi có preview
    std::unique_ptr<display::X11Preview> preview_;    // cửa sổ X11
    std::unique_ptr<DetectWorker> detector_;          // luồng NPU, chỉ có khi có model
    std::unique_ptr<StreamOutput> stream_;            // phát lại, chỉ có khi có 'stream'
    std::unique_ptr<DecodeWorker> worker_;            // luồng giải mã
    std::unique_ptr<camera::RtspSource> src_;         // luồng nhận
};

}  // namespace pipeline
