#pragma once

// =============================================================================
// rtsp_publisher.hpp - Đẩy luồng H.264 lên RTSP server (mediamtx) bằng GStreamer
//
//   luồng gọi push()              luồng riêng của RtspPublisher
//   ───────────────               ──────────────────────────────────────────────────
//   gói H.264 ──push()──► hàng đợi ──► appsrc ! h264parse ! rtspclientsink ──► mediamtx
//              (copy, không chặn)                                                │
//                                         VLC / ffplay / trình duyệt (WebRTC) ◄──┘
//
// - Kết nối / thử lại / ngắt đều làm trên luồng riêng: mạng chậm hay server tắt
//   không bao giờ làm chậm luồng giải mã.
// - Server chưa chạy / bị tắt: báo lỗi 1 lần, tự thử lại mỗi kRetry giây.
// - Sau khi nối (lại), chỉ gửi từ khung IDR; wantKeyframe() báo cho bên mã hóa
//   tạo IDR ngay để người xem không phải chờ hết GOP.
// =============================================================================

#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "pipeline/bounded_queue.hpp"

namespace encode {

class RtspPublisher {
public:
    explicit RtspPublisher(std::string url);   // tạo luồng riêng, nối ngay
    ~RtspPublisher();                          // dừng luồng, đóng kết nối

    RtspPublisher(const RtspPublisher&) = delete;
    RtspPublisher& operator=(const RtspPublisher&) = delete;

    // Gửi 1 gói H.264 (Annex B, 1 khung). key: khung IDR. Copy vào hàng đợi, không chặn.
    void push(const uint8_t* data, size_t size, bool key);

    // true nếu đang chờ IDR để bắt đầu gửi (vừa nối / nối lại) → bên mã hóa nên tạo IDR
    bool wantKeyframe() const { return waitKey_; }

    bool connected() const { return connected_; }   // đã chạy ổn >= 1 s không lỗi
    const std::string& url() const { return url_; }

private:
    static constexpr std::chrono::seconds kRetry{3};
    static constexpr std::chrono::seconds kSettle{1};   // PLAYING + không lỗi bao lâu thì coi là đã nối

    struct Packet {
        std::vector<uint8_t> data;
        bool key = false;
    };

    void run();
    bool start();
    void teardown();
    bool checkBus();   // false nếu có lỗi

    std::string url_;
    pipeline::BoundedQueue<Packet> queue_{30};   // ~2 s ở 15 fps

    // Chỉ luồng riêng dùng
    GstElement* pipeline_ = nullptr;
    GstElement* appsrc_ = nullptr;
    bool playing_ = false;
    bool loggedDown_ = false;   // đã báo lỗi cho đợt mất kết nối này
    std::chrono::steady_clock::time_point playingSince_{};

    std::atomic<bool> waitKey_{true};
    std::atomic<bool> connected_{false};
    std::thread thread_;   // khai báo cuối: tạo sau cùng
};

}  // namespace encode
