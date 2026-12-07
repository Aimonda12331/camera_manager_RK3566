#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "camera/camera_config.hpp"
#include "camera/log.hpp"
#include "camera/rtsp_source.hpp"
#include "decode/mpp_decoder.hpp"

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

// Một camera đang chạy + bộ giải mã + bộ đếm của nó
struct Running {
    // THỨ TỰ QUAN TRỌNG: thành viên bị hủy theo thứ tự NGƯỢC khai báo.
    // dec khai báo trước src → src (và luồng gọi dec) bị hủy trước, rồi mới hủy dec.
    // Đảo lại thì luồng của src có thể gọi vào decoder đã bị hủy → crash.
    std::unique_ptr<decode::MppDecoder> dec;   // chỉ được dùng trên luồng của src
    std::unique_ptr<camera::RtspSource> src;
    std::atomic<uint64_t> frames{0}, keyframes{0}, bytes{0};   // khung nén nhận được
    std::atomic<uint64_t> decoded{0};                          // khung đã giải mã ra NV12
    bool snapshotDone = false;                                 // chỉ dùng trên luồng của src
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

    // Đặt biến môi trường CAM_SNAPSHOT_DIR=/thư/mục để lưu khung giải mã đầu tiên
    // của mỗi camera ra file .nv12 (kiểm tra ảnh có đúng không)
    const char* snapshotDir = std::getenv("CAM_SNAPSHOT_DIR");

    // ---------- 3. Tạo nguồn + bộ giải mã cho từng camera RTSP đang bật ----------
    std::vector<std::unique_ptr<Running>> running;
    for (const auto& c : cams) {
        if (!c.enabled) continue;
        if (c.type != camera::SourceType::Rtsp) {
            camera::logLine("[" + c.name + "] bỏ qua: chưa hỗ trợ usb");
            continue;
        }

        auto r = std::make_unique<Running>();
        try {
            r->dec = std::make_unique<decode::MppDecoder>(c.codec);
        } catch (const std::exception& e) {
            camera::logLine("[" + c.name + "] " + e.what(), true);
            continue;
        }
        r->src = std::make_unique<camera::RtspSource>(c);
        Running* p = r.get();   // lambda giữ con trỏ thô; r sống tới cuối main nên an toàn
        const std::string name = c.name;

        // Callback chạy trên luồng của source. Giải mã bằng phần cứng rất nhanh
        // (vài ms / khung) nên tạm làm ngay tại đây. Sau này khi thêm RGA/NPU sẽ
        // tách sang luồng riêng để không chặn việc nhận khung.
        // start() luôn thành công: camera tắt lúc đầu thì source tự thử lại.
        bool ok = r->src->start([p, name, snapshotDir](const camera::EncodedFrame& f) {
            p->frames++;
            p->bytes += f.data.size();
            if (f.keyframe) p->keyframes++;

            p->dec->decode(f.data.data(), f.data.size(), f.ptsNs,
                           [p, &name, snapshotDir](const decode::DecodedFrame& d) {
                p->decoded++;
                if (p->snapshotDone) return;
                p->snapshotDone = true;
                camera::logLine("[" + name + "] khung giải mã đầu tiên: " +
                                std::to_string(d.width) + "x" + std::to_string(d.height) +
                                " NV12, dma-buf fd=" + std::to_string(d.fd));
                if (snapshotDir) {
                    std::string file = std::string(snapshotDir) + "/" + name + "_" +
                                       std::to_string(d.width) + "x" + std::to_string(d.height) + ".nv12";
                    if (decode::writeNv12(d, file)) camera::logLine("[" + name + "] đã lưu " + file);
                }
            });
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
            uint64_t d = r->decoded.exchange(0);
            // online = đang nhận khung; OFFLINE = đang chờ / đang kết nối lại
            // pkt = số gói nén nhận được / giây (có thể gồm cả gói chỉ chứa SEI)
            // dec = số khung giải mã ra ảnh / giây = fps THẬT của camera
            camera::logLine("[" + r->src->config().name + "] " +
                            (r->src->connected() ? "online " : "OFFLINE ") +
                            "pkt=" + std::to_string(f) + "  dec=" + std::to_string(d) + " fps  " +
                            std::to_string(b * 8 / 1000) + " kbit/s  key=" + std::to_string(k) +
                            "  reconnect=" + std::to_string(r->src->reconnects()));
        }
    }

    camera::logLine("đang dừng...");
    running.clear();   // hủy Running -> ~RtspSource() -> stop()
    return 0;
}