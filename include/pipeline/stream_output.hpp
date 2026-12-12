#pragma once

// =============================================================================
// stream_output.hpp - Phát lại video đã vẽ kết quả nhận diện
//
//   NV12 gốc (MPP) ─RGA─► NV12 riêng ─vẽ khung + nhãn (CPU)─► MPP H.264 ─► RTSP (mediamtx)
//   2560x1440            1280x720                              ~2 Mbit/s     rtsp://.../<path>
//
// Vì sao phải copy bằng RGA rồi mới vẽ: ảnh MPP giải mã ra còn được dùng làm
// khung tham chiếu cho các khung sau, vẽ thẳng lên đó sẽ làm hỏng hình.
// Chạy trên luồng giải mã (mỗi khung khoảng 15-20 ms: RGA + vẽ + mã hóa).
// =============================================================================

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "camera/camera_config.hpp"
#include "detect/detector.hpp"
#include "encode/mpp_encoder.hpp"
#include "encode/rtsp_publisher.hpp"
#include "image/rga_resizer.hpp"

namespace pipeline {

class StreamOutput {
public:
    // Vùng cảnh báo cần vẽ: tọa độ 0..1 theo ảnh camera; alert = đang có vật thể (vẽ đỏ)
    struct Zone {
        std::string name;
        std::vector<std::pair<float, float>> points;
        bool alert = false;
    };

    // url: địa chỉ đầy đủ, vd rtsp://127.0.0.1:8554/tapo_c222. Ném lỗi nếu RGA / MPP khởi tạo lỗi.
    StreamOutput(const std::string& name, const camera::StreamConfig& cfg, const std::string& url);

    // Gọi trên luồng giải mã cho mỗi khung. dets: kết quả nhận diện gần nhất
    // (tọa độ theo ảnh nv12). zones: vùng cảnh báo. info: chữ vẽ ở góc trên phải (rỗng = không vẽ).
    // false nếu RGA / mã hóa lỗi.
    bool push(const image::ImageView& nv12, int64_t ptsNs, const std::vector<detect::Detection>& dets,
              const std::vector<Zone>& zones, const std::string& info);

    // Thống kê, gọi từ luồng nào cũng được
    uint64_t takeFrames() { return frames_.exchange(0); }
    uint64_t takeBytes() { return bytes_.exchange(0); }
    uint64_t takeUs() { return us_.exchange(0); }   // tổng µs (RGA + vẽ + mã hóa)
    bool connected() const { return pub_.connected(); }
    const std::string& url() const { return url_; }

private:
    void draw(const std::vector<detect::Detection>& dets, const std::vector<Zone>& zones, const std::string& info);

    std::string name_, url_;
    image::RgaResizer rga_;
    encode::MppEncoder enc_;
    encode::RtspPublisher pub_;
    int thick_, textScale_;   // độ dày viền, cỡ chữ theo chiều cao video

    std::atomic<uint64_t> frames_{0}, bytes_{0}, us_{0};
};

}  // namespace pipeline
