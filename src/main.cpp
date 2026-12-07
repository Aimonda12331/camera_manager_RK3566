#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "camera/camera_config.hpp"
#include "camera/log.hpp"
#include "camera/rtsp_source.hpp"

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }   // Ctrl+C -> chỉ bật cờ, việc dừng làm ở main

std::string describe(const camera::CameraConfig& c) {
    if (c.type == camera::SourceType::Rtsp) {
        return "rtsp  " + c.maskedUrl() + "  " + c.codec +
               "  latency=" + std::to_string(c.latencyMs) + "ms";
    }
    return "usb   " + c.device + "  " + c.format + "  " +
           std::to_string(c.width) + "x" + std::to_string(c.height) +
           "@" + std::to_string(c.fps);
}

// Một camera đang chạy + bộ đếm của nó
struct Running {
    std::unique_ptr<camera::RtspSource> src;
    std::atomic<uint64_t> frames{0}, keyframes{0}, bytes{0};
};

}  // namespace

int main(int argc, char* argv[]) {
    gst_init(&argc, &argv);
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    const std::string path = argc > 1 ? argv[1] : DEFAULT_CONFIG_PATH;

    // ---------- 1. Đọc config ----------
    std::vector<camera::CameraConfig> cams;
    try {
        cams = camera::loadCameraConfig(path);
    } catch (const std::exception& e) {
        camera::logLine(std::string("[config] ") + e.what(), true);
        return 1;
    }

    // ---------- 2. In danh sách camera ----------
    for (const auto& c : cams)
        camera::logLine("[config] " + c.name + (c.enabled ? "        " : "  (tắt)  ") + describe(c));

    // ---------- 3. Tạo nguồn cho từng camera RTSP đang bật ----------
    std::vector<std::unique_ptr<Running>> running;
    for (const auto& c : cams) {
        if (!c.enabled) continue;
        if (c.type != camera::SourceType::Rtsp) {
            camera::logLine("[" + c.name + "] bỏ qua: chưa hỗ trợ usb");
            continue;
        }

        auto r = std::make_unique<Running>();
        r->src = std::make_unique<camera::RtspSource>(c);
        Running* p = r.get();   // lambda giữ con trỏ thô; r sống tới cuối main nên an toàn

        // Callback chạy trên luồng của source → chỉ cộng biến atomic, không làm việc nặng.
        // start() luôn thành công: camera tắt lúc đầu thì source tự thử lại.
        bool ok = r->src->start([p](const camera::EncodedFrame& f) {
            p->frames++;
            p->bytes += f.data.size();
            if (f.keyframe) p->keyframes++;
        });
        if (ok) running.push_back(std::move(r));
    }

    if (running.empty()) {
        camera::logLine("không có camera nào chạy được, thoát", true);
        return 1;
    }

    // ---------- 4. Mỗi giây in fps và bitrate cho tới khi Ctrl+C ----------
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        for (auto& r : running) {
            // exchange(0): lấy giá trị đếm được trong 1 giây vừa qua và reset về 0
            // trong một thao tác, không lỡ khung nào do luồng source đang cộng song song
            uint64_t f = r->frames.exchange(0);
            uint64_t k = r->keyframes.exchange(0);
            uint64_t b = r->bytes.exchange(0);
            // online = đang nhận khung; OFFLINE = đang chờ / đang kết nối lại
            camera::logLine("[" + r->src->config().name + "] " +
                            (r->src->connected() ? "online " : "OFFLINE ") +
                            std::to_string(f) + " fps  " +
                            std::to_string(b * 8 / 1000) + " kbit/s  key=" + std::to_string(k) +
                            "  reconnect=" + std::to_string(r->src->reconnects()));
        }
    }

    camera::logLine("đang dừng...");
    running.clear();   // hủy Running -> ~RtspSource() -> stop()
    return 0;
}