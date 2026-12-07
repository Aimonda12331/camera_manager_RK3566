#pragma once

// =============================================================================
// x11_preview.hpp - Cửa sổ xem trước qua X11 (ví dụ X server của MobaXterm)
//
//   ảnh BGRX 640x360 (CPU) ──push()──► appsrc ! queue ! videoconvert ! ximagesink
//                                                                      │ X11 qua SSH
//                                                                      ▼
//                                                              cửa sổ trên Windows
//
// - Chỉ dùng để XEM / DEBUG. X11 qua SSH gửi ảnh chưa nén (~14 MB/s ở 640x360@15),
//   nên phải dùng ảnh nhỏ (đã thu nhỏ bằng RGA).
// - push() không chặn: nếu X11 hiển thị chậm hơn camera thì khung cũ bị bỏ.
// - Lỗi hiển thị (đóng cửa sổ, ...) chỉ tắt preview, không làm dừng chương trình.
//   NGOẠI LỆ: nếu phiên SSH bị đóng hẳn, Xlib mất kết nối và sẽ thoát cả tiến trình
//   (hành vi mặc định của Xlib, không chặn được) → không bật preview khi chạy thật.
//
// Thay sink để thử không cần X11, ví dụ lưu JPEG:
//   CAM_PREVIEW_SINK="jpegenc ! multifilesink location=/tmp/p_%03d.jpg"
// =============================================================================

#include <gst/gst.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace display {

class X11Preview {
public:
    // Khung chữ nhật vẽ đè lên ảnh (tọa độ theo ảnh preview), màu BGRX (0x00RRGGBB)
    struct Box {
        int x1, y1, x2, y2;
        uint32_t color;
    };

    // title: tên cửa sổ. width/height: kích thước ảnh BGRX sẽ push.
    // sink: phần cuối pipeline (mặc định ximagesink cho MobaXterm).
    // Ném std::runtime_error nếu không dựng được pipeline.
    X11Preview(const std::string& title, int width, int height,
               const std::string& sink = defaultSink());
    ~X11Preview();

    X11Preview(const X11Preview&) = delete;
    X11Preview& operator=(const X11Preview&) = delete;

    // Copy 1 ảnh BGRX (stride tính bằng BYTE) vào pipeline. false nếu preview đã tắt do lỗi.
    bool push(const uint8_t* bgrx, int strideBytes);

    bool alive() const { return alive_; }

    // Đặt danh sách khung sẽ vẽ lên các ảnh push() sau đó (vd kết quả nhận diện).
    // Gọi từ luồng nào cũng được.
    void setBoxes(std::vector<Box> boxes);

    // ximagesink handle-events=false: X server của MobaXterm không hỗ trợ XInput2,
    // để mặc định (true) sẽ bị lỗi BadValue và thoát.
    static std::string defaultSink() { return "ximagesink sync=false handle-events=false"; }

private:
    bool checkBus();   // có lỗi → tắt preview
    void drawBoxes(uint8_t* bgrx, int strideBytes);   // vẽ boxes_ (viền 2 điểm ảnh)

    std::string title_;
    int width_, height_;
    GstElement* pipeline_ = nullptr;
    GstElement* appsrc_ = nullptr;
    bool alive_ = false;
    uint64_t pushed_ = 0;

    std::mutex boxMu_;
    std::vector<Box> boxes_;
};

}  // namespace display
