#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <thread>

#include "app/camera_manager.hpp"
#include "app/event_log.hpp"
#include "app/web_server.hpp"
#include "camera/camera_config.hpp"
#include "camera/log.hpp"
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
    const std::string modelsPath = std::string(MODELS_DIR) + "/models.yaml";   // model lưu cùng file .rknn

    // ---------- 1. Đọc config ----------
    camera::AppConfig app;
    try {
        app = camera::loadAppConfig(path, modelsPath);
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

    // ---------- 3. Log lên web + lưu sự kiện ra file ----------
    // Thứ tự khai báo = thứ tự hủy ngược: web dừng trước, rồi camera, rồi log, cuối cùng nơi lưu sự kiện
    app::EventStore store(EVENTS_DIR, app.events);
    opt.onDetect = [&store](const std::string& cam, const std::string& label, float score) {
        store.detection(cam, label, score);
    };
    opt.onZone = [&store](const std::string& cam, const std::string& zone, const std::string& label, float score) {
        store.zone(cam, zone, label, score);
    };
    app::EventLog events;
    camera::logSink() = [&events, &store](const std::string& msg, bool error) {
        events.push(msg, error);
        if (error) store.error(msg);   // dòng lỗi cũng lưu lại để xem về sau
    };

    // ---------- 4. Chạy các camera đang bật (mỗi model nạp 1 lần, camera dùng bản clone) ----------
    auto mgr = std::make_unique<app::CameraManager>(path, modelsPath, app, opt, store);
    mgr->startEnabled();

    // ---------- 5. Giao diện web (CAM_WEB_PORT, mặc định 8080) ----------
    const char* portEnv = std::getenv("CAM_WEB_PORT");
    std::unique_ptr<app::WebServer> web;
    try {
        web = std::make_unique<app::WebServer>(*mgr, events, store, WEB_DIR, MODELS_DIR, portEnv ? std::atoi(portEnv) : 8080);
    } catch (const std::exception& e) {
        camera::logLine(std::string("[web] ") + e.what(), true);
    }

    if (!web && mgr->runningCount() == 0) {
        camera::logLine("không có camera nào chạy được và không có web, thoát", true);
        mgr.reset();
        camera::logSink() = nullptr;
        return 1;
    }

    // ---------- 6. Mỗi giây in thống kê cho tới khi Ctrl+C ----------
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        mgr->tick();
    }

    camera::logLine("đang dừng...");
    web.reset();               // không nhận yêu cầu mới nữa
    mgr.reset();               // mỗi CameraPipeline tự dừng các luồng theo đúng thứ tự
    camera::logSink() = nullptr;
    return 0;
}
