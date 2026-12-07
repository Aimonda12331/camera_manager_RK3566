#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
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
#include "display/x11_preview.hpp"
#include "image/rga_resizer.hpp"
#include "pipeline/decode_worker.hpp"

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

// Một camera đang chạy: 2 luồng
//   luồng nhận  (src)    : RTSP → khung nén → worker->submit()   (không bao giờ chặn)
//   luồng giải mã (worker): MPP → NV12 → RGA (yolo + preview) → cửa sổ X11
struct Running {
    // THỨ TỰ QUAN TRỌNG: thành viên bị hủy theo thứ tự NGƯỢC khai báo.
    //   src hủy đầu tiên   → luồng nhận dừng, không còn ai gọi worker->submit()
    //   worker hủy kế tiếp → luồng giải mã dừng, không còn ai dùng RGA / preview
    //   rồi mới tới preview, toPreview, toYolo.
    // Đảo thứ tự thì một luồng có thể gọi vào object đã bị hủy → crash.
    std::unique_ptr<image::RgaResizer> toYolo;       // NV12 → RGB 640x640 letterbox (đầu vào NPU)
    std::unique_ptr<image::RgaResizer> toPreview;    // NV12 → BGRX 640x360 (hiển thị X11)
    std::unique_ptr<display::X11Preview> preview;    // cửa sổ X11, chỉ có khi CAM_PREVIEW=1
    std::unique_ptr<pipeline::DecodeWorker> worker;  // luồng giải mã + RGA
    std::unique_ptr<camera::RtspSource> src;         // luồng nhận

    std::atomic<uint64_t> frames{0}, keyframes{0}, bytes{0};   // khung nén nhận được
    std::atomic<uint64_t> decoded{0};                          // khung đã giải mã ra NV12
    std::atomic<uint64_t> rgaUs{0}, rgaCount{0};               // tổng thời gian RGA (µs), số lần
    bool snapshotDone = false;                                 // chỉ dùng trên luồng giải mã
};

// Lưu khung đầu tiên: ảnh gốc NV12 + 2 ảnh RGA ra, để kiểm tra bằng mắt
void saveSnapshot(const std::string& dir, const std::string& name, const decode::DecodedFrame& d,
                  const image::RgaResizer& yolo, const image::RgaResizer& preview) {
    const std::string base = dir + "/" + name;
    const std::string src  = base + "_" + std::to_string(d.width) + "x" + std::to_string(d.height) + ".nv12";
    if (decode::writeNv12(d, src)) camera::logLine("[" + name + "] đã lưu " + src);

    const std::string y = base + "_yolo_640x640.rgb";
    if (yolo.writeRaw(y)) camera::logLine("[" + name + "] đã lưu " + y);

    const std::string p = base + "_preview_640x360.bgrx";
    if (preview.writeRaw(p)) camera::logLine("[" + name + "] đã lưu " + p);
}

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

    // Đặt biến môi trường CAM_SNAPSHOT_DIR=/thư/mục để lưu khung đầu tiên của mỗi
    // camera (ảnh giải mã NV12 + ảnh sau RGA) ra file, kiểm tra ảnh có đúng không
    const char* snapshotDir = std::getenv("CAM_SNAPSHOT_DIR");

    // CAM_TEST_SLOW_MS=60 : ngủ thêm N ms mỗi khung trên luồng giải mã, giả lập việc
    // nặng (vd NPU) để thử luồng nhận không bị chặn và cơ chế bỏ khung tới khung I
    const char* slowEnv = std::getenv("CAM_TEST_SLOW_MS");
    const int slowMs = slowEnv ? std::atoi(slowEnv) : 0;

    // CAM_PREVIEW=1 : mở cửa sổ xem trước cho mỗi camera qua X11 (MobaXterm)
    // CAM_PREVIEW_SINK : thay ximagesink bằng sink khác (để thử khi không có X11)
    const char* previewEnv = std::getenv("CAM_PREVIEW");
    const char* previewSink = std::getenv("CAM_PREVIEW_SINK");
    bool wantPreview = previewEnv && std::string(previewEnv) == "1";
    if (wantPreview && !previewSink && !std::getenv("DISPLAY")) {
        camera::logLine("[preview] chưa có DISPLAY: hãy chạy trong phiên SSH của MobaXterm "
                        "có bật X11-Forwarding. Bỏ qua preview.", true);
        wantPreview = false;
    }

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
            r->toYolo = std::make_unique<image::RgaResizer>(
                640, 640, image::PixelFormat::RGB888, image::Fit::Letterbox);
            r->toPreview = std::make_unique<image::RgaResizer>(
                640, 360, image::PixelFormat::BGRX8888, image::Fit::Stretch);
        } catch (const std::exception& e) {
            camera::logLine("[" + c.name + "] " + e.what(), true);
            continue;
        }
        if (wantPreview) {
            try {   // preview lỗi thì vẫn chạy camera bình thường
                r->preview = std::make_unique<display::X11Preview>(
                    c.name, 640, 360,
                    previewSink ? std::string(previewSink) : display::X11Preview::defaultSink());
            } catch (const std::exception& e) {
                camera::logLine("[" + c.name + "] " + e.what(), true);
            }
        }
        Running* p = r.get();   // lambda giữ con trỏ thô; r sống tới cuối main nên an toàn
        const std::string name = c.name;

        // ----- Luồng giải mã: mỗi khung NV12 từ MPP → RGA → preview -----
        // Chạy trên luồng riêng của DecodeWorker, nên chậm cũng không chặn luồng nhận.
        auto onDecoded = [p, name, snapshotDir, slowMs](const decode::DecodedFrame& d) {
            p->decoded++;

            // Mô tả buffer NV12 của MPP cho RGA (zero-copy: chỉ truyền fd)
            image::ImageView v;
            v.fd      = d.fd;
            v.width   = d.width;
            v.height  = d.height;
            v.wstride = d.horStride;   // NV12: 1 byte/điểm ở mặt Y → stride byte = stride điểm ảnh
            v.hstride = d.verStride;
            v.format  = image::PixelFormat::NV12;

            bool ok1 = p->toYolo->process(v);
            bool ok2 = p->toPreview->process(v);
            if (ok1 && ok2) {
                double ms = p->toYolo->lastMs() + p->toPreview->lastMs();
                p->rgaUs += static_cast<uint64_t>(ms * 1000);
                p->rgaCount++;
            }

            // Đưa ảnh BGRX 640x360 lên cửa sổ. CPU đọc dma-buf RGA vừa ghi →
            // phải đồng bộ cache trước (beginCpuAccess) rồi mới copy.
            if (ok2 && p->preview && p->preview->alive()) {
                const image::DmaBuffer& b = p->toPreview->buffer();
                const image::ImageView o = p->toPreview->output();
                b.beginCpuAccess();
                p->preview->push(b.data(), o.wstride * image::bytesPerPixel(o.format));
                b.endCpuAccess();
            }

            if (slowMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(slowMs));

            if (p->snapshotDone) return;
            p->snapshotDone = true;
            camera::logLine("[" + name + "] khung đầu tiên: " +
                            std::to_string(d.width) + "x" + std::to_string(d.height) +
                            " NV12 fd=" + std::to_string(d.fd) +
                            "  RGA yolo " + std::to_string(p->toYolo->lastMs()) + " ms" +
                            ", preview " + std::to_string(p->toPreview->lastMs()) + " ms");
            if (snapshotDir) saveSnapshot(snapshotDir, name, d, *p->toYolo, *p->toPreview);
        };
        try {
            r->worker = std::make_unique<pipeline::DecodeWorker>(name, c.codec, onDecoded);
        } catch (const std::exception& e) {
            camera::logLine("[" + c.name + "] " + e.what(), true);
            continue;
        }

        // ----- Luồng nhận: chỉ đếm + chuyển khung nén sang luồng giải mã -----
        // start() luôn thành công: camera tắt lúc đầu thì source tự thử lại.
        r->src = std::make_unique<camera::RtspSource>(c);
        bool ok = r->src->start([p](const camera::EncodedFrame& f) {
            p->frames++;
            p->bytes += f.data.size();
            if (f.keyframe) p->keyframes++;
            p->worker->submit(f);   // copy vào hàng đợi, không chặn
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
            uint64_t rgaUs = r->rgaUs.exchange(0);
            uint64_t rgaN  = r->rgaCount.exchange(0);
            uint64_t drop  = r->worker->takeDropped();
            size_t   qMax  = r->worker->takeMaxDepth();
            // Thời gian RGA trung bình mỗi khung (cả 2 lần resize), 1 chữ số thập phân
            char rga[16];
            std::snprintf(rga, sizeof(rga), "%.1f", rgaN ? rgaUs / 1000.0 / rgaN : 0.0);
            // online = đang nhận khung; OFFLINE = đang chờ / đang kết nối lại
            // pkt = số gói nén nhận được / giây (có thể gồm cả gói chỉ chứa SEI)
            // dec = số khung giải mã ra ảnh / giây = fps THẬT của camera
            // rga = ms RGA trung bình / khung (yolo + preview)
            // q = số khung nhiều nhất đang chờ trong hàng đợi giải mã (0-1 là theo kịp)
            // drop = số khung bị bỏ vì luồng giải mã không theo kịp
            camera::logLine("[" + r->src->config().name + "] " +
                            (r->src->connected() ? "online " : "OFFLINE ") +
                            "pkt=" + std::to_string(f) + "  dec=" + std::to_string(d) + " fps  " +
                            "rga=" + rga + " ms  q=" + std::to_string(qMax) +
                            " drop=" + std::to_string(drop) + "  " +
                            std::to_string(b * 8 / 1000) + " kbit/s  key=" + std::to_string(k) +
                            "  reconnect=" + std::to_string(r->src->reconnects()));
        }
    }

    camera::logLine("đang dừng...");
    running.clear();   // hủy Running -> ~RtspSource() -> stop()
    return 0;
}