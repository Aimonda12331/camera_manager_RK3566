// =============================================================================
// rtsp_source.cpp - Đọc luồng H.264/H.265 từ camera RTSP bằng GStreamer
//
// Pipeline (dựng bằng API, không dùng gst_parse_launch):
//
//   rtspsrc ──(pad-added)──► rtpXXXdepay ─► XXXparse ─► capsfilter ─► appsink
//   kết nối camera            bóc gói RTP    gom khung   ép định dạng  giao cho C++
//
// Vòng đời (toàn bộ nằm trên luồng riêng run()):
//
//   start() ─► run():  ┌─ buildPipeline() → PLAYING
//                      │  readLoop(): đọc khung cho tới khi lỗi / EOS / watchdog / stop()
//                      │  teardown(): NULL + unref
//                      │  chờ backoff 1 → 2 → 4 → … → 30 s
//                      └─ lặp lại
//   stop()  ─► running_ = false, đánh thức waitFor(), join luồng
//
// Chỉ luồng run() đụng tới pipeline_, sink_, depay_ → không cần khóa cho chúng.
// =============================================================================

#include "camera/rtsp_source.hpp"

#include <gst/app/gstappsink.h>

#include <algorithm>   // std::min
#include <utility>     // std::move

#include "camera/log.hpp"

namespace camera {

RtspSource::RtspSource(CameraConfig cfg) : cfg_(std::move(cfg)) {}

// Hủy object mà quên gọi stop() vẫn an toàn: luồng được dừng và join ở đây
RtspSource::~RtspSource() { stop(); }

// -----------------------------------------------------------------------------
// Tạo element và thêm ngay vào pipeline.
// Element mới tạo có "floating ref"; gst_bin_add nhận lấy ref đó, nên từ đây
// pipeline sở hữu element. Khi unref pipeline, mọi element tự được giải phóng.
// -----------------------------------------------------------------------------
static GstElement* addElement(GstElement* pipeline, const std::string& factory, const char* name) {
    GstElement* e = gst_element_factory_make(factory.c_str(), name);
    if (!e) {
        logLine("không tạo được element '" + factory + "' (thiếu plugin?)", true);
        return nullptr;
    }
    gst_bin_add(GST_BIN(pipeline), e);
    return e;
}

// -----------------------------------------------------------------------------
// Dựng pipeline: tạo element → đặt thuộc tính → nối.
// Trả về false nếu thiếu plugin hoặc không nối được. Khi đó pipeline_ có thể
// đã được tạo một phần; teardown() sẽ dọn.
// -----------------------------------------------------------------------------
bool RtspSource::buildPipeline() {
    const std::string& c = cfg_.codec;   // "h264" hoặc "h265"

    pipeline_ = gst_pipeline_new(cfg_.name.c_str());

    // ---------- 1. Tạo element ----------
    GstElement* src    = addElement(pipeline_, "rtspsrc", "src");
    depay_             = addElement(pipeline_, "rtp" + c + "depay", "depay");
    GstElement* parse  = addElement(pipeline_, c + "parse", "parse");
    GstElement* filter = addElement(pipeline_, "capsfilter", "filter");
    GstElement* sink   = addElement(pipeline_, "appsink", "sink");
    if (!src || !depay_ || !parse || !filter || !sink) return false;

    // Pipeline đã giữ sink; giữ thêm 1 ref cho sink_ để teardown() unref cho cân
    sink_ = GST_ELEMENT(gst_object_ref(sink));

    // ---------- 2. Đặt thuộc tính ----------
    // Lưu ý: g_object_set là hàm có số tham số thay đổi, KHÔNG tự đổi kiểu.
    // Phải truyền đúng kiểu (guint, guint64...) và kết thúc bằng nullptr.

    // rtspsrc
    const std::string url = cfg_.fullUrl();   // có user:pass, không được in ra log
    g_object_set(src,
                 "location", url.c_str(),
                 "latency",  static_cast<guint>(cfg_.latencyMs),   // bộ đệm chống giật (ms)
                 nullptr);
    // "protocols" là kiểu flags → đặt bằng chuỗi cho gọn, khỏi include gst/rtsp
    gst_util_set_object_arg(G_OBJECT(src), "protocols", "tcp");
    // Camera không trả lời khi kết nối / gửi lệnh → báo lỗi sau 5 s (mặc định 20 s).
    // Đơn vị: micro giây.
    g_object_set(src, "tcp-timeout", static_cast<guint64>(5) * 1000000, nullptr);

    // parse: chèn VPS/SPS/PPS trước MỖI khung I → bộ giải mã (MPP) bắt đầu được
    // từ bất kỳ khung I nào, không cần chờ thông tin cấu hình gửi lúc đầu
    g_object_set(parse, "config-interval", -1, nullptr);

    // capsfilter: byte-stream (có start code 00 00 00 01) và mỗi buffer = 1 khung (au)
    GstCaps* caps = gst_caps_new_simple(("video/x-" + c).c_str(),
                                        "stream-format", G_TYPE_STRING, "byte-stream",
                                        "alignment",     G_TYPE_STRING, "au",
                                        nullptr);
    g_object_set(filter, "caps", caps, nullptr);
    gst_caps_unref(caps);   // filter đã giữ bản của nó

    // appsink
    g_object_set(sink,
                 "sync",        FALSE,   // giao khung ngay, không chờ theo đồng hồ
                 "max-buffers", 4u,      // giữ tối đa 4 khung chờ lấy
                 "drop",        TRUE,    // đầy thì bỏ khung cũ, không để RAM tăng mãi
                 nullptr);

    // ---------- 3. Nối element ----------
    // Phần cố định: depay ! parse ! filter ! sink
    if (!gst_element_link_many(depay_, parse, filter, sink, nullptr)) {
        logLine("[" + cfg_.name + "] không nối được depay ! parse ! filter ! sink", true);
        return false;
    }
    // rtspsrc chỉ tạo pad sau khi bắt tay với camera → nối trong signal "pad-added".
    // Truyền this để hàm static onPadAdded biết đang xử lý source nào.
    g_signal_connect(src, "pad-added", G_CALLBACK(&RtspSource::onPadAdded), this);
    return true;
}

// -----------------------------------------------------------------------------
// Được rtspsrc gọi mỗi lần tạo một pad mới (thường 1 video + 1 audio).
// Chạy trên LUỒNG CỦA GSTREAMER, không phải luồng run().
// Hàm static vì signal của GLib là hàm C; object được truyền qua `user`.
// -----------------------------------------------------------------------------
void RtspSource::onPadAdded(GstElement*, GstPad* pad, gpointer user) {
    auto* self = static_cast<RtspSource*>(user);

    // Đọc caps của pad: application/x-rtp, media=video|audio, encoding-name=H265...
    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (!caps) caps = gst_pad_query_caps(pad, nullptr);
    const GstStructure* st = gst_caps_get_structure(caps, 0);
    const gchar* media     = gst_structure_get_string(st, "media");
    const gchar* encoding  = gst_structure_get_string(st, "encoding-name");
    std::string info = std::string(media ? media : "?") + "/" + (encoding ? encoding : "?");
    bool isVideo = media && std::string(media) == "video";
    gst_caps_unref(caps);

    // Chỉ lấy video. Pad audio để trống, rtspsrc tự bỏ dữ liệu của nó.
    if (!isVideo) {
        logLine("[" + self->cfg_.name + "] bỏ qua pad " + info);
        return;
    }

    GstPad* sinkPad = gst_element_get_static_pad(self->depay_, "sink");   // +1 ref
    if (gst_pad_is_linked(sinkPad)) {   // đã nối một luồng video rồi
        gst_object_unref(sinkPad);
        return;
    }

    GstPadLinkReturn ret = gst_pad_link(pad, sinkPad);
    if (ret == GST_PAD_LINK_OK) {
        logLine("[" + self->cfg_.name + "] đã nối pad " + info);
    } else {   // thường gặp: config ghi h265 nhưng camera gửi H264
        logLine("[" + self->cfg_.name + "] không nối được pad " + info +
                " (codec trong config: " + self->cfg_.codec + ")", true);
    }
    gst_object_unref(sinkPad);
}

// -----------------------------------------------------------------------------
// start(): chỉ tạo luồng. Việc kết nối (kể cả thất bại) nằm trong run(),
// nên camera đang tắt lúc khởi động cũng không sao: run() sẽ thử lại.
// -----------------------------------------------------------------------------
bool RtspSource::start(FrameCallback cb) {
    if (running_) return true;
    cb_ = std::move(cb);
    running_ = true;
    thread_ = std::thread(&RtspSource::run, this);
    return true;
}

// -----------------------------------------------------------------------------
// stop(): báo dừng, đánh thức run() nếu nó đang ngủ chờ kết nối lại, rồi join.
// Đặt running_ trong khi giữ mu_ để tránh "lỡ thông báo": nếu không khóa,
// run() có thể vừa kiểm tra running_ (còn true), chưa kịp ngủ thì notify đã
// xảy ra → run() ngủ hết cả thời gian chờ (tới 30 s) mới thấy cờ dừng.
// -----------------------------------------------------------------------------
void RtspSource::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

// -----------------------------------------------------------------------------
// Hủy pipeline. Gọi được nhiều lần (pipeline_ == nullptr thì không làm gì).
// Phải chuyển về NULL trước khi unref: GStreamer cần dừng các luồng bên trong
// và rtspsrc gửi lệnh TEARDOWN cho camera.
// -----------------------------------------------------------------------------
void RtspSource::teardown() {
    connected_ = false;
    if (pipeline_) {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        if (sink_) { gst_object_unref(sink_); sink_ = nullptr; }
        gst_object_unref(pipeline_);   // giải phóng luôn mọi element bên trong
        pipeline_ = nullptr;
        depay_    = nullptr;           // con trỏ mượn, chỉ đặt lại
    }
}

// -----------------------------------------------------------------------------
// Ngủ tối đa d, nhưng thức dậy ngay khi stop() gọi notify_all().
// Nếu dùng std::this_thread::sleep_for thì Ctrl+C phải chờ hết thời gian ngủ.
// -----------------------------------------------------------------------------
void RtspSource::waitFor(std::chrono::milliseconds d) {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, d, [this] { return !running_; });   // điều kiện chống thức nhầm
}

// -----------------------------------------------------------------------------
// Lấy hết message ERROR / EOS đang chờ trên bus, không đợi.
// Trả về false nếu có ít nhất 1 message như vậy → cần kết nối lại.
// -----------------------------------------------------------------------------
bool RtspSource::checkBus() {
    GstBus* bus = gst_element_get_bus(pipeline_);   // +1 ref
    bool ok = true;

    while (GstMessage* msg = gst_bus_pop_filtered(
               bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError* e = nullptr;
            gchar* dbg = nullptr;   // thông tin debug chi tiết, tạm không in
            gst_message_parse_error(msg, &e, &dbg);
            logLine("[" + cfg_.name + "] LỖI từ " + GST_OBJECT_NAME(msg->src) + ": " + e->message, true);
            g_error_free(e);
            g_free(dbg);
        } else {
            logLine("[" + cfg_.name + "] hết luồng (EOS)", true);
        }
        gst_message_unref(msg);
        ok = false;
    }
    gst_object_unref(bus);
    return ok;
}

// -----------------------------------------------------------------------------
// Vòng trong: đọc khung từ appsink cho tới khi
//   - bus báo ERROR / EOS,
//   - watchdog: quá kWatchdog giây không có khung,
//   - hoặc stop() được gọi.
// Trả về true nếu đã nhận được ít nhất 1 khung (dùng để reset backoff).
// -----------------------------------------------------------------------------
bool RtspSource::readLoop() {
    using clock = std::chrono::steady_clock;   // steady: không bị ảnh hưởng khi đổi giờ hệ thống
    bool gotFrame  = false;
    auto lastFrame = clock::now();             // tính cả thời gian bắt tay ban đầu

    while (running_) {
        // Chờ khung tối đa 100 ms (không chờ mãi) để còn quay lại kiểm tra
        // running_, bus và watchdog
        GstSample* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink_), 100 * GST_MSECOND);

        if (sample) {
            GstBuffer* buf = gst_sample_get_buffer(sample);   // mượn, không unref riêng
            GstMapInfo map;
            if (buf && gst_buffer_map(buf, &map, GST_MAP_READ)) {
                EncodedFrame f;
                // Copy ra khỏi GStreamer: sau gst_sample_unref, bộ nhớ có thể bị dùng lại
                f.data.assign(map.data, map.data + map.size);
                f.ptsNs    = GST_BUFFER_PTS_IS_VALID(buf) ? static_cast<int64_t>(GST_BUFFER_PTS(buf)) : -1;
                // DELTA_UNIT = khung phụ thuộc khung trước (P/B). Không có cờ này = khung I
                f.keyframe = !GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT);
                gst_buffer_unmap(buf, &map);

                if (!gotFrame) logLine("[" + cfg_.name + "] đã nhận khung đầu tiên");
                gotFrame   = true;
                connected_ = true;   // có khung thật mới tính là online
                lastFrame  = clock::now();
                if (cb_) cb_(f);     // callback chạy trên luồng này → phải xử lý nhanh
            }
            gst_sample_unref(sample);
        }

        if (!checkBus()) return gotFrame;   // lỗi hoặc EOS

        // Watchdog: rút dây mạng, camera treo... thường KHÔNG sinh lỗi trên bus,
        // luồng chỉ im lặng. Không có watchdog thì sẽ chờ mãi.
        if (clock::now() - lastFrame > kWatchdog) {
            logLine("[" + cfg_.name + "] không nhận được khung trong " +
                    std::to_string(kWatchdog.count()) + " s", true);
            return gotFrame;
        }
    }
    return gotFrame;   // stop() được gọi
}

// -----------------------------------------------------------------------------
// Vòng ngoài, chạy trên luồng riêng: kết nối → đọc → hủy → chờ → kết nối lại.
// Thời gian chờ (backoff) tăng gấp đôi sau mỗi lần thất bại: 1, 2, 4, 8, 16, 30, 30...
// để camera tắt lâu thì không bị spam kết nối và log.
// -----------------------------------------------------------------------------
void RtspSource::run() {
    int backoffS = 1;

    while (running_) {
        logLine("[" + cfg_.name + "] kết nối " + cfg_.maskedUrl());   // URL đã che mật khẩu

        bool gotFrame = false;
        // PLAYING thường trả về ASYNC (kết nối chạy nền). Lỗi kết nối sẽ tới qua
        // bus, readLoop() bắt được. Chỉ FAILURE mới là hỏng ngay lập tức.
        if (buildPipeline() &&
            gst_element_set_state(pipeline_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
            gotFrame = readLoop();
        } else {
            logLine("[" + cfg_.name + "] không khởi động được pipeline", true);
        }
        teardown();

        if (!running_) break;   // stop() được gọi → thoát, không kết nối lại

        // Đã chạy được rồi mới rớt → nhiều khả năng chỉ chập chờn, thử lại nhanh.
        // Chưa lần nào có khung → giữ backoff đang tăng.
        if (gotFrame) backoffS = 1;
        ++reconnects_;
        logLine("[" + cfg_.name + "] kết nối lại sau " + std::to_string(backoffS) + " s");
        waitFor(std::chrono::seconds(backoffS));
        backoffS = std::min(backoffS * 2, kMaxBackoffS);
    }
    logLine("[" + cfg_.name + "] luồng đọc đã dừng");
}

}  // namespace camera
