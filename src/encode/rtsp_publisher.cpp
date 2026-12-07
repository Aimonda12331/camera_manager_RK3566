// =============================================================================
// rtsp_publisher.cpp - Hàng đợi + luồng riêng: appsrc → h264parse → rtspclientsink
// =============================================================================

#include "encode/rtsp_publisher.hpp"

#include <gst/app/gstappsrc.h>

#include <utility>

#include "camera/log.hpp"

namespace encode {

RtspPublisher::RtspPublisher(std::string url) : url_(std::move(url)) {
    thread_ = std::thread(&RtspPublisher::run, this);
}

RtspPublisher::~RtspPublisher() {
    queue_.close();
    if (thread_.joinable()) thread_.join();   // run() tự teardown trước khi thoát
}

void RtspPublisher::push(const uint8_t* data, size_t size, bool key) {
    // Đang chờ IDR: bỏ khung P ngay tại đây (người xem không giải mã được P thiếu IDR)
    if (waitKey_) {
        if (!key) return;
        waitKey_ = false;
    }
    Packet p;
    p.data.assign(data, data + size);
    p.key = key;
    if (!queue_.tryPush(std::move(p))) {
        // Hàng đợi đầy (server nhận chậm): đã mất 1 khung → các khung P sau hỏng, chờ IDR
        waitKey_ = true;
    }
}

bool RtspPublisher::start() {
    // appsrc is-live + do-timestamp : gắn thời gian lúc push (luồng trực tiếp)
    // h264parse config-interval=-1  : chèn SPS/PPS trước mỗi IDR (đã có từ MPP, thêm cho chắc)
    // rtspclientsink                : RTSP RECORD lên server, TCP để không mất gói
    const std::string desc =
        "appsrc name=src is-live=true format=time do-timestamp=true "
        "caps=video/x-h264,stream-format=byte-stream,alignment=au "
        "! h264parse config-interval=-1 "
        "! rtspclientsink protocols=tcp latency=0 location=\"" + url_ + "\"";

    GError* err = nullptr;
    pipeline_ = gst_parse_launch(desc.c_str(), &err);
    if (err) {
        camera::logLine(std::string("[stream] lỗi tạo pipeline: ") + err->message, true);
        g_error_free(err);
        if (pipeline_) gst_object_unref(pipeline_);
        pipeline_ = nullptr;
        return false;
    }
    appsrc_ = gst_bin_get_by_name(GST_BIN(pipeline_), "src");
    playing_ = false;
    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        checkBus();
        teardown();
        return false;
    }
    waitKey_ = true;   // bắt đầu gửi từ IDR kế tiếp (bên mã hóa sẽ tạo ngay)
    return true;
}

void RtspPublisher::teardown() {
    connected_ = false;
    playing_ = false;
    if (!pipeline_) return;
    gst_element_set_state(pipeline_, GST_STATE_NULL);
    gst_object_unref(appsrc_);
    gst_object_unref(pipeline_);
    pipeline_ = appsrc_ = nullptr;
}

bool RtspPublisher::checkBus() {
    GstBus* bus = gst_element_get_bus(pipeline_);
    bool ok = true;
    while (GstMessage* msg = gst_bus_pop_filtered(
               bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS |
                                                GST_MESSAGE_STATE_CHANGED))) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_STATE_CHANGED) {
            if (GST_MESSAGE_SRC(msg) == GST_OBJECT(pipeline_)) {
                GstState oldS, newS;
                gst_message_parse_state_changed(msg, &oldS, &newS, nullptr);
                if (newS == GST_STATE_PLAYING && !playing_) {
                    playing_ = true;
                    playingSince_ = std::chrono::steady_clock::now();
                }
            }
        } else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError* e = nullptr;
            gchar* dbg = nullptr;
            gst_message_parse_error(msg, &e, &dbg);
            if (!loggedDown_)
                camera::logLine("[stream] " + url_ + ": " + e->message + " (mediamtx đã chạy chưa?). "
                                "Thử lại mỗi " + std::to_string(kRetry.count()) + " s", true);
            loggedDown_ = true;
            g_error_free(e);
            g_free(dbg);
            ok = false;
        } else {   // EOS: server đóng
            ok = false;
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);

    // rtspclientsink có thể báo PLAYING rồi mới báo lỗi kết nối → chỉ coi là đã nối
    // khi đã PLAYING liên tục kSettle mà không có lỗi
    if (ok && playing_ && !connected_ &&
        std::chrono::steady_clock::now() - playingSince_ >= kSettle) {
        connected_ = true;
        camera::logLine("[stream] đang phát " + url_);
        loggedDown_ = false;
    }
    return ok;
}

void RtspPublisher::run() {
    auto retryAt = std::chrono::steady_clock::now();
    while (!queue_.closed()) {
        auto pkt = queue_.pop(std::chrono::milliseconds(100));
        const auto now = std::chrono::steady_clock::now();

        if (!pipeline_) {
            if (now < retryAt) continue;           // chờ tới lượt thử lại, gói bị bỏ
            retryAt = now + kRetry;
            if (!start()) continue;
        }
        if (!checkBus()) {                         // lỗi / server đóng → ngắt, thử lại sau
            teardown();
            retryAt = now + kRetry;
            continue;
        }
        if (!pkt) continue;

        GstBuffer* buf = gst_buffer_new_allocate(nullptr, pkt->data.size(), nullptr);
        gst_buffer_fill(buf, 0, pkt->data.data(), pkt->data.size());
        if (!pkt->key) GST_BUFFER_FLAG_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT);
        gst_app_src_push_buffer(GST_APP_SRC(appsrc_), buf);   // nhận quyền sở hữu buf
    }
    teardown();
}

}  // namespace encode
