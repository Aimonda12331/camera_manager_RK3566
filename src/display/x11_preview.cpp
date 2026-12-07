// =============================================================================
// x11_preview.cpp - Đẩy ảnh BGRX vào GStreamer (appsrc) để hiển thị qua ximagesink
//
// Ở đây dùng gst_parse_launch vì pipeline cố định, không có pad động, và phần
// sink cần thay được bằng chuỗi (CAM_PREVIEW_SINK) để thử khi không có X11.
// =============================================================================

#include "display/x11_preview.hpp"

#include <gst/app/gstappsrc.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "camera/log.hpp"

namespace display {

X11Preview::X11Preview(const std::string& title, int width, int height, const std::string& sink)
    : title_(title), width_(width), height_(height) {
    // appsrc:
    //   is-live + do-timestamp : nguồn trực tiếp, tự gắn thời gian lúc push
    //   max-buffers=2 + leaky-type=downstream : hàng đợi đầy thì bỏ khung CŨ,
    //                                           push() không bao giờ bị chặn
    //   caps : báo cho phần sau biết định dạng ảnh (framerate 0/1 = không cố định)
    // queue leaky: thêm 1 lớp bỏ khung nếu X11 hiển thị chậm (mạng SSH chậm)
    // videoconvert: đổi BGRx sang định dạng X server cần (thường không phải làm gì)
    const std::string desc =
        "appsrc name=src is-live=true format=time do-timestamp=true "
        "max-buffers=2 leaky-type=downstream "
        "caps=video/x-raw,format=BGRx,width=" + std::to_string(width) +
        ",height=" + std::to_string(height) + ",framerate=0/1 "
        "! queue max-size-buffers=2 leaky=downstream "
        "! videoconvert "
        "! " + sink;

    GError* err = nullptr;
    pipeline_ = gst_parse_launch(desc.c_str(), &err);
    if (err) {
        std::string msg = err->message;
        g_error_free(err);
        if (pipeline_) gst_object_unref(pipeline_);
        pipeline_ = nullptr;
        throw std::runtime_error("X11Preview: lỗi tạo pipeline: " + msg);
    }
    appsrc_ = gst_bin_get_by_name(GST_BIN(pipeline_), "src");   // +1 ref, unref ở destructor

    // Tên cửa sổ: ximagesink lấy từ tag "title" đi kèm luồng
    gst_element_send_event(appsrc_, gst_event_new_tag(
        gst_tag_list_new(GST_TAG_TITLE, title.c_str(), nullptr)));

    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        checkBus();   // in lý do (vd: không mở được DISPLAY)
        gst_object_unref(appsrc_);
        gst_object_unref(pipeline_);
        appsrc_ = pipeline_ = nullptr;
        throw std::runtime_error("X11Preview: không mở được cửa sổ (DISPLAY có đúng không?)");
    }
    alive_ = true;
    camera::logLine("[preview] " + title + ": mở cửa sổ " + std::to_string(width) + "x" +
                    std::to_string(height));
}

X11Preview::~X11Preview() {
    if (pipeline_) {
        gst_element_set_state(pipeline_, GST_STATE_NULL);   // đóng cửa sổ
        gst_object_unref(appsrc_);
        gst_object_unref(pipeline_);
    }
}

bool X11Preview::push(const uint8_t* bgrx, int strideBytes) {
    if (!alive_) return false;
    if (!checkBus()) return false;

    // Cấp buffer GStreamer mới và copy từng dòng, bỏ phần đệm stride của nguồn.
    // 640x360x4 ≈ 0.9 MB / khung: copy bằng CPU mất ~1 ms, chấp nhận được cho preview.
    const size_t rowBytes = static_cast<size_t>(width_) * 4;
    GstBuffer* buf = gst_buffer_new_allocate(nullptr, rowBytes * height_, nullptr);
    GstMapInfo map;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return false;
    }
    for (int r = 0; r < height_; ++r)
        std::memcpy(map.data + r * rowBytes, bgrx + static_cast<size_t>(r) * strideBytes, rowBytes);
    drawBoxes(map.data, static_cast<int>(rowBytes));   // vẽ lên bản copy, ảnh RGA giữ nguyên
    gst_buffer_unmap(buf, &map);

    // push_buffer NHẬN quyền sở hữu buf → không unref ở đây
    GstFlowReturn ret = gst_app_src_push_buffer(GST_APP_SRC(appsrc_), buf);
    if (ret != GST_FLOW_OK) {
        camera::logLine("[preview] " + title_ + ": push lỗi (" +
                        gst_flow_get_name(ret) + "), tắt preview", true);
        alive_ = false;
        return false;
    }
    ++pushed_;
    return true;
}

void X11Preview::setBoxes(std::vector<Box> boxes) {
    std::lock_guard<std::mutex> lk(boxMu_);
    boxes_ = std::move(boxes);
}

void X11Preview::drawBoxes(uint8_t* img, int strideBytes) {
    std::vector<Box> boxes;
    {
        std::lock_guard<std::mutex> lk(boxMu_);
        boxes = boxes_;
    }
    constexpr int kThick = 2;
    auto px = [&](int x, int y, uint32_t c) {
        if (x < 0 || y < 0 || x >= width_ || y >= height_) return;
        std::memcpy(img + static_cast<size_t>(y) * strideBytes + x * 4, &c, 4);
    };
    for (const Box& b : boxes) {
        const int x1 = std::clamp(b.x1, 0, width_ - 1), x2 = std::clamp(b.x2, 0, width_ - 1);
        const int y1 = std::clamp(b.y1, 0, height_ - 1), y2 = std::clamp(b.y2, 0, height_ - 1);
        for (int t = 0; t < kThick; ++t) {
            for (int x = x1; x <= x2; ++x) { px(x, y1 + t, b.color); px(x, y2 - t, b.color); }
            for (int y = y1; y <= y2; ++y) { px(x1 + t, y, b.color); px(x2 - t, y, b.color); }
        }
    }
}

// Lỗi trên bus (đóng cửa sổ, mất X server...) → tắt preview, chương trình chạy tiếp
bool X11Preview::checkBus() {
    GstBus* bus = gst_element_get_bus(pipeline_);
    bool ok = true;
    while (GstMessage* msg = gst_bus_pop_filtered(
               bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError* e = nullptr;
            gchar* dbg = nullptr;
            gst_message_parse_error(msg, &e, &dbg);
            camera::logLine("[preview] " + title_ + ": " + e->message + ", tắt preview", true);
            g_error_free(e);
            g_free(dbg);
        }
        gst_message_unref(msg);
        ok = false;
    }
    gst_object_unref(bus);
    if (!ok) alive_ = false;
    return ok;
}

}  // namespace display
