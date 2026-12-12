#pragma once

#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "camera/camera_config.hpp"
#include "camera/encoded_frame.hpp"

namespace camera {

// Nguồn camera RTSP: tự kết nối, đọc khung H.264/H.265 đã nén, tự kết nối lại
// khi lỗi hoặc mất tín hiệu. Mỗi object chạy một luồng riêng.
//
//   RtspSource src(cfg);
//   src.start([](EncodedFrame&& f) { ... });   // gọi trên luồng của src, f được chuyển giao (move)
//   ...
//   src.stop();                                      // hoặc để destructor tự gọi
class RtspSource {
public:
    // Hàm được gọi mỗi khi có khung mới (chạy trên luồng riêng của source)
    // f được giao hẳn cho callback: muốn giữ lại thì std::move(f), không phải copy
    using FrameCallback = std::function<void(EncodedFrame&& f)>;

    explicit RtspSource(CameraConfig cfg);
    ~RtspSource();

    // Giữ con trỏ GStreamer và std::thread bên trong -> cấm copy
    RtspSource(const RtspSource&) = delete;
    RtspSource& operator=(const RtspSource&) = delete;

    void start(FrameCallback cb);   // chạy luồng: kết nối, đọc khung, tự kết nối lại
    void stop();                    // dừng luồng, giải phóng pipeline

    const CameraConfig& config() const { return cfg_; }
    bool connected() const { return connected_; }
    int reconnects() const { return reconnects_; }

private:
    bool buildPipeline();   // tạo + nối element bằng API
    static void onPadAdded(GstElement* src, GstPad* pad, gpointer self);
    void teardown();        // NULL + unref pipeline
    void run();             // vòng ngoài: kết nối -> đọc -> lỗi -> chờ -> kết nối lại
    bool readLoop();        // vòng trong: đọc khung; true = đã nhận được ít nhất 1 khung
    bool checkBus();        // false = có lỗi hoặc hết luồng
    void waitFor(std::chrono::milliseconds d);   // ngủ, nhưng thức dậy ngay khi stop()

    CameraConfig cfg_;
    FrameCallback cb_;

    GstElement* pipeline_ = nullptr;
    GstElement* depay_    = nullptr;   // mượn, pipeline_ giữ; dùng trong onPadAdded
    GstElement* sink_     = nullptr;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<int>  reconnects_{0};

    std::mutex mu_;                  // dùng cùng cv_ cho waitFor()
    std::condition_variable cv_;

    // Không nhận được khung nào trong khoảng này -> coi như mất kết nối
    static constexpr std::chrono::seconds kWatchdog{5};
    static constexpr int kMaxBackoffS = 30;
};

}  // namespace camera