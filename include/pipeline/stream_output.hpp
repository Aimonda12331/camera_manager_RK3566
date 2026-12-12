#pragma once

// =============================================================================
// stream_output.hpp - Phát lại video đã vẽ kết quả nhận diện, trên LUỒNG RIÊNG
//
//   luồng giải mã                         luồng mã hóa (của StreamOutput)
//   ─────────────────────────────────     ───────────────────────────────────────────
//   NV12 gốc ─RGA─► slot (3 slot) ──────► vẽ khung + nhãn (CPU) ─► MPP H.264 ─► RTSP
//   2560x1440       1280x720  ~2-3 ms     ~15-20 ms / khung
//   (submit, không chờ mã hóa)
//
// Vì sao tách luồng: mã hóa ~15-20 ms / khung. Làm ngay trên luồng giải mã thì
// camera 2K@25 (40 ms / khung) dễ không kịp → hàng đợi giải mã đầy → bỏ khung tới
// khung I → hình đứng. Giờ luồng giải mã chỉ chép ảnh bằng RGA rồi đi tiếp;
// bộ mã hóa chậm thì chỉ mất khung PHÁT LẠI, giải mã + nhận diện không ảnh hưởng.
//
// Vì sao phải chép bằng RGA rồi mới vẽ: ảnh MPP giải mã ra còn được dùng làm khung
// tham chiếu cho các khung sau, vẽ thẳng lên đó sẽ làm hỏng hình; và buffer đó chỉ
// hợp lệ trong callback của luồng giải mã.
//
// 3 slot quay vòng: luồng mã hóa đọc 1 slot, tối đa 2 ảnh chờ theo thứ tự. Mạng hay
// đưa khung tới theo cụm (2-3 khung cách nhau 1 ms), 2 chỗ chờ đủ đỡ cụm đó. Đã đủ
// 2 ảnh chờ mà có ảnh mới → bỏ ảnh chờ CŨ NHẤT (không dồn hàng, trễ tối đa 2 khung).
//
// Chỉ nhận đúng số khung / giây trong cấu hình (stream.fps): camera 25 fps phát 15 fps
// thì 10 khung / giây bị bỏ ngay ở submit(), không tốn RGA lẫn mã hóa.
// =============================================================================

#include <array>
#include <atomic>
#include <deque>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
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
    ~StreamOutput();   // dừng luồng mã hóa

    StreamOutput(const StreamOutput&) = delete;
    StreamOutput& operator=(const StreamOutput&) = delete;

    // Gọi trên luồng giải mã cho mỗi khung (chỉ MỘT luồng). Chỉ RGA chép ảnh vào slot
    // rồi trả về, không chờ mã hóa. dets: kết quả nhận diện gần nhất (tọa độ ảnh nv12).
    // zones: vùng cảnh báo. info: chữ góc trên phải (rỗng = không vẽ).
    // false nếu khung bị bỏ (quá fps cấu hình) hoặc RGA lỗi.
    bool submit(const image::ImageView& nv12, int64_t ptsNs, std::vector<detect::Detection> dets,
                std::vector<Zone> zones, std::string info);

    // Thống kê, gọi từ luồng nào cũng được
    uint64_t takeFrames() { return frames_.exchange(0); }      // khung đã mã hóa
    uint64_t takeBytes() { return bytes_.exchange(0); }
    uint64_t takeUs() { return us_.exchange(0); }              // tổng µs (RGA + vẽ + mã hóa)
    uint64_t takeReplaced() { return replaced_.exchange(0); }  // ảnh chờ bị bỏ (mã hóa không kịp)
    bool connected() const { return pub_.connected(); }
    const std::string& url() const { return url_; }

private:
    // Một ảnh chờ mã hóa: ảnh đã RGA + những gì cần vẽ lên nó
    struct Slot {
        std::unique_ptr<image::RgaResizer> rga;
        int64_t ptsNs = 0;
        uint64_t rgaUs = 0;
        std::vector<detect::Detection> dets;
        std::vector<Zone> zones;
        std::string info;
    };
    static constexpr int kSlots = 3;
    static std::array<Slot, kSlots> makeSlots(const camera::StreamConfig& cfg);

    void run();                  // luồng mã hóa
    void draw(const Slot& s);    // vẽ lên ảnh của slot (trên luồng mã hóa)

    std::string name_, url_;
    std::array<Slot, kSlots> slots_;  // khai báo TRƯỚC enc_: enc_ cần stride của ảnh RGA
    encode::MppEncoder enc_;     // chỉ dùng trên luồng mã hóa
    encode::RtspPublisher pub_;
    int thick_, textScale_;      // độ dày viền, cỡ chữ theo chiều cao video

    // Giới hạn fps (chỉ luồng giải mã dùng)
    const std::chrono::steady_clock::duration interval_;
    std::chrono::steady_clock::time_point next_{};

    std::mutex mu_;              // bảo vệ pending_, reading_, stop_
    std::condition_variable cv_;
    std::deque<int> pending_;    // slot chờ mã hóa, cũ trước mới sau (tối đa kSlots - 1)
    int reading_ = -1;           // slot luồng mã hóa đang dùng (-1 = không)
    bool stop_ = false;

    std::atomic<uint64_t> frames_{0}, bytes_{0}, us_{0}, replaced_{0};

    std::thread thread_;         // khai báo CUỐI: tạo sau cùng, khi mọi thứ trên đã sẵn sàng
};

}  // namespace pipeline
