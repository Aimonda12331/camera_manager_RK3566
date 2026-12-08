#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "camera/camera_config.hpp"
#include "camera/log.hpp"
#include "detect/detector.hpp"
#include "pipeline/camera_pipeline.hpp"

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }   // Ctrl+C -> chỉ bật cờ, việc dừng làm ở main

std::string describe(const camera::CameraConfig& c) {
    std::string s;
    if (c.type == camera::SourceType::Rtsp) {
        s = "rtsp  " + c.maskedUrl() + "  " + c.codec + "  latency=" + std::to_string(c.latencyMs) + "ms";
    } else {
        s = "usb   " + c.device + "  " + c.format + "  " + std::to_string(c.width) + "x" +
            std::to_string(c.height) + "@" + std::to_string(c.fps);
    }
    if (!c.model.empty()) s += "  model=" + c.model;
    if (c.stream.enabled)
        s += "  stream=" + std::to_string(c.stream.width) + "x" + std::to_string(c.stream.height) + "@" +
             std::to_string(c.stream.bitrateKbps) + "kbps";
    return s;
}

}  // namespace

int main(int argc, char* argv[]) {
    gst_init(&argc, &argv);
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    const std::string path = argc > 1 ? argv[1] : DEFAULT_CONFIG_PATH;

    // ---------- 1. Đọc config ----------
    camera::AppConfig app;
    try {
        app = camera::loadAppConfig(path);
    } catch (const std::exception& e) {
        camera::logLine(std::string("[config] ") + e.what(), true);
        return 1;
    }

    // ---------- 2. In danh sách model + camera ----------
    for (const auto& m : app.models)
        camera::logLine("[config] model " + m.name + "  " + m.type + "  " + m.path);
    for (const auto& c : app.cameras)
        camera::logLine("[config] " + c.name + (c.enabled ? "        " : "  (tắt)  ") + describe(c));

    pipeline::CameraPipeline::Options opt;

    // Đặt biến môi trường CAM_SNAPSHOT_DIR=/thư/mục để lưu khung đầu tiên của mỗi
    // camera (ảnh giải mã NV12 + ảnh sau RGA) ra file, kiểm tra ảnh có đúng không
    if (const char* s = std::getenv("CAM_SNAPSHOT_DIR")) opt.snapshotDir = s;

    // CAM_PREVIEW=1 : mở cửa sổ xem trước cho mỗi camera qua X11 (MobaXterm)
    // CAM_PREVIEW_SINK : thay ximagesink bằng sink khác (để thử khi không có X11)
    const char* previewEnv = std::getenv("CAM_PREVIEW");
    const char* previewSink = std::getenv("CAM_PREVIEW_SINK");
    if (previewSink) opt.previewSink = previewSink;
    opt.preview = previewEnv && std::string(previewEnv) == "1";
    if (opt.preview && !previewSink && !std::getenv("DISPLAY")) {
        camera::logLine("[preview] chưa có DISPLAY: hãy chạy trong phiên SSH của MobaXterm "
                        "có bật X11-Forwarding. Bỏ qua preview.", true);
        opt.preview = false;
    }

    // ---------- 3. Nạp model (mỗi model 1 lần, chỉ model có camera đang bật dùng) ----------
    // Mỗi camera nhận 1 bản clone() (context riêng, dùng chung trọng số).
    std::map<std::string, std::unique_ptr<detect::Detector>> models;
    for (const auto& c : app.cameras) {
        if (!c.enabled || c.model.empty() || models.count(c.model)) continue;
        for (const auto& m : app.models) {
            if (m.name != c.model) continue;
            try {
                models[m.name] = detect::createDetector(m);
            } catch (const std::exception& e) {
                camera::logLine("[npu] " + std::string(e.what()) + " → các camera dùng model '" +
                                m.name + "' chạy không nhận diện", true);
                models[m.name] = nullptr;
            }
        }
    }

    // ---------- 4. Tạo các luồng cho từng camera RTSP đang bật ----------
    std::vector<std::unique_ptr<pipeline::CameraPipeline>> running;
    for (const auto& c : app.cameras) {
        if (!c.enabled) continue;
        if (c.type != camera::SourceType::Rtsp) {
            camera::logLine("[" + c.name + "] bỏ qua: chưa hỗ trợ usb");
            continue;
        }
        std::unique_ptr<detect::Detector> det;
        if (!c.model.empty() && models[c.model]) {
            try {
                det = models[c.model]->clone();
            } catch (const std::exception& e) {
                camera::logLine("[" + c.name + "] nhận diện lỗi: " + e.what() + " → chạy không nhận diện", true);
            }
        }
        try {
            running.push_back(std::make_unique<pipeline::CameraPipeline>(
                c, std::move(det), c.stream.enabled ? app.streamServer + "/" + c.name : "", opt));
        } catch (const std::exception& e) {
            camera::logLine("[" + c.name + "] " + e.what(), true);
        }
    }

    if (running.empty()) {
        camera::logLine("không có camera nào chạy được, thoát", true);
        return 1;
    }

    // ---------- 5. Mỗi giây in thống kê cho tới khi Ctrl+C ----------
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        for (auto& r : running) r->tick();
    }

    camera::logLine("đang dừng...");
    running.clear();   // mỗi CameraPipeline tự dừng các luồng theo đúng thứ tự
    return 0;
}
