#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "camera/camera_config.hpp"
#include "camera/log.hpp"
#include "camera/rtsp_source.hpp"
#include "decode/mpp_decoder.hpp"
#include "detect/detector.hpp"
#include "detect/postprocess.hpp"
#include "display/x11_preview.hpp"
#include "image/rga_resizer.hpp"
#include "pipeline/decode_worker.hpp"
#include "pipeline/detect_worker.hpp"
#include "pipeline/stream_output.hpp"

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

// Một camera đang chạy, tối đa 3 luồng:
//   luồng nhận    (src)    : RTSP → khung nén → worker->submit()          (không chặn)
//   luồng giải mã (worker) : MPP → NV12 ─┬→ detector->submit() (RGA ảnh vào model, không chờ NPU)
//                                        ├→ RGA preview → cửa sổ X11
//                                        └→ stream: RGA → vẽ lastDets → mã hóa H.264 → RTSP
//   luồng NPU   (detector) : ảnh mới nhất → Detector::detect() → lastDets
struct Running {
    // Bộ đếm + kết quả: khai báo ĐẦU để sống lâu hơn mọi luồng bên dưới
    std::atomic<uint64_t> frames{0}, keyframes{0}, bytes{0};   // khung nén nhận được
    std::atomic<uint64_t> decoded{0};                          // khung đã giải mã ra NV12
    std::atomic<uint64_t> rgaUs{0}, rgaCount{0};               // tổng thời gian RGA (µs), số lần
    std::atomic<uint64_t> outFps{0}, npuFps{0};                // số đo giây trước, vẽ lên stream
    bool snapshotDone = false;                                 // chỉ dùng trên luồng giải mã

    std::mutex detMu;                                          // bảo vệ lastDets
    std::vector<detect::Detection> lastDets;                   // kết quả nhận diện gần nhất

    // THỨ TỰ QUAN TRỌNG: thành viên bị hủy theo thứ tự NGƯỢC khai báo.
    //   src hủy đầu tiên    → luồng nhận dừng, không còn ai gọi worker->submit()
    //   worker hủy kế tiếp  → luồng giải mã dừng, không còn ai dùng stream, detector->submit(), preview
    //   stream hủy          → đóng kết nối RTSP
    //   detector hủy tiếp   → luồng NPU dừng, không còn ai ghi lastDets / setBoxes
    //   rồi mới tới preview, toPreview và các biến ở trên.
    std::unique_ptr<image::RgaResizer> toPreview;    // NV12 → BGRX 640x360 (hiển thị X11), chỉ có khi có preview
    std::unique_ptr<display::X11Preview> preview;    // cửa sổ X11, chỉ có khi CAM_PREVIEW=1
    std::unique_ptr<pipeline::DetectWorker> detector;// luồng NPU, chỉ có khi camera có 'model'
    std::unique_ptr<pipeline::StreamOutput> stream;  // phát lại, chỉ có khi camera có 'stream'
    std::unique_ptr<pipeline::DecodeWorker> worker;  // luồng giải mã
    std::unique_ptr<camera::RtspSource> src;         // luồng nhận
};

constexpr int kPreviewW = 640, kPreviewH = 360;

// Lưu khung đầu tiên: ảnh gốc NV12 + ảnh preview + ảnh vào model, để kiểm tra bằng mắt
void saveSnapshot(const std::string& dir, const std::string& name, const decode::DecodedFrame& d,
                  const Running& r) {
    const std::string base = dir + "/" + name;
    const std::string src = base + "_" + std::to_string(d.width) + "x" + std::to_string(d.height) + ".nv12";
    if (decode::writeNv12(d, src)) camera::logLine("[" + name + "] đã lưu " + src);

    const std::string p = base + "_preview_" + std::to_string(kPreviewW) + "x" + std::to_string(kPreviewH) + ".bgrx";
    if (r.toPreview && r.toPreview->writeRaw(p)) camera::logLine("[" + name + "] đã lưu " + p);

    if (r.detector) {
        const detect::InputSpec in = r.detector->detector().input();
        const std::string y = base + "_model_" + std::to_string(in.width) + "x" + std::to_string(in.height) + ".rgb";
        if (r.detector->writeLastInput(y)) camera::logLine("[" + name + "] đã lưu " + y);
    }
}

// "person:2 car:1" từ danh sách vật thể
std::string summarize(const std::vector<detect::Detection>& dets) {
    std::map<std::string, int> count;
    for (const auto& d : dets) count[d.label.empty() ? "#" + std::to_string(d.classId) : d.label]++;
    std::string s;
    for (const auto& kv : count) s += (s.empty() ? "" : " ") + kv.first + ":" + std::to_string(kv.second);
    return s.empty() ? "-" : s;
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

    // Đặt biến môi trường CAM_SNAPSHOT_DIR=/thư/mục để lưu khung đầu tiên của mỗi
    // camera (ảnh giải mã NV12 + ảnh sau RGA) ra file, kiểm tra ảnh có đúng không
    const char* snapshotDir = std::getenv("CAM_SNAPSHOT_DIR");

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
    std::vector<std::unique_ptr<Running>> running;
    for (const auto& c : app.cameras) {
        if (!c.enabled) continue;
        if (c.type != camera::SourceType::Rtsp) {
            camera::logLine("[" + c.name + "] bỏ qua: chưa hỗ trợ usb");
            continue;
        }

        auto r = std::make_unique<Running>();
        Running* p = r.get();   // lambda giữ con trỏ thô; r sống tới cuối main nên an toàn
        const std::string name = c.name;

        // Ảnh preview (RGA ~7 ms/khung) chỉ tạo khi có cửa sổ X11, không bật thì không tốn gì
        if (wantPreview) {
            try {   // preview lỗi thì vẫn chạy camera bình thường
                r->toPreview = std::make_unique<image::RgaResizer>(
                    kPreviewW, kPreviewH, image::PixelFormat::BGRX8888, image::Fit::Stretch);
                r->preview = std::make_unique<display::X11Preview>(
                    c.name, kPreviewW, kPreviewH,
                    previewSink ? std::string(previewSink) : display::X11Preview::defaultSink());
            } catch (const std::exception& e) {
                camera::logLine("[" + c.name + "] " + e.what(), true);
                r->preview.reset();
                r->toPreview.reset();
            }
        }

        // ----- Luồng NPU (nếu camera có model) -----
        if (!c.model.empty() && models[c.model]) {
            try {
                auto onResult = [p](const pipeline::DetectWorker::Result& res) {
                    // Vẽ lên preview: đổi tọa độ ảnh gốc → ảnh preview 640x360 (kéo giãn)
                    if (p->preview && res.srcW > 0 && res.srcH > 0) {
                        const float sx = static_cast<float>(kPreviewW) / res.srcW;
                        const float sy = static_cast<float>(kPreviewH) / res.srcH;
                        std::vector<display::X11Preview::Box> boxes;
                        for (const auto& d : res.dets)
                            boxes.push_back({static_cast<int>(d.x1 * sx), static_cast<int>(d.y1 * sy),
                                             static_cast<int>(d.x2 * sx), static_cast<int>(d.y2 * sy),
                                             detect::classColor(d.classId)});
                        p->preview->setBoxes(std::move(boxes));
                    }
                    std::lock_guard<std::mutex> lk(p->detMu);
                    p->lastDets = res.dets;
                };
                r->detector = std::make_unique<pipeline::DetectWorker>(
                    name, models[c.model]->clone(), onResult);
            } catch (const std::exception& e) {
                camera::logLine("[" + c.name + "] nhận diện lỗi: " + e.what() + " → chạy không nhận diện", true);
            }
        }

        // ----- Phát lại (nếu camera có 'stream') -----
        if (c.stream.enabled) {
            try {
                r->stream = std::make_unique<pipeline::StreamOutput>(
                    name, c.stream, app.streamServer + "/" + c.name);
            } catch (const std::exception& e) {
                camera::logLine("[" + c.name + "] phát lại lỗi: " + e.what() + " → chạy không phát", true);
            }
        }

        // ----- Luồng giải mã: mỗi khung NV12 từ MPP → RGA → NPU + preview + phát lại -----
        auto onDecoded = [p, name, snapshotDir](const decode::DecodedFrame& d) {
            p->decoded++;

            // Mô tả buffer NV12 của MPP cho RGA (zero-copy: chỉ truyền fd)
            image::ImageView v;
            v.fd      = d.fd;
            v.width   = d.width;
            v.height  = d.height;
            v.wstride = d.horStride;   // NV12: 1 byte/điểm ở mặt Y → stride byte = stride điểm ảnh
            v.hstride = d.verStride;
            v.format  = image::PixelFormat::NV12;

            // Ảnh vào model: RGA ngay tại đây (vài ms), NPU chạy ở luồng riêng, không chờ
            double ms = 0;
            bool okDet = true;
            if (p->detector) {
                okDet = p->detector->submit(v);
                ms += p->detector->lastRgaMs();
            }
            // Ảnh preview: chỉ khi cửa sổ còn mở (đóng cửa sổ thì thôi resize)
            const bool wantPrev = p->preview && p->preview->alive();
            bool okPrev = false;
            if (wantPrev) {
                okPrev = p->toPreview->process(v);
                ms += p->toPreview->lastMs();
            }
            if ((p->detector || wantPrev) && okDet && (okPrev || !wantPrev)) {
                p->rgaUs += static_cast<uint64_t>(ms * 1000);
                p->rgaCount++;
            }

            // Đưa ảnh BGRX 640x360 lên cửa sổ. CPU đọc dma-buf RGA vừa ghi →
            // phải đồng bộ cache trước (beginCpuAccess) rồi mới copy.
            if (okPrev) {
                const image::DmaBuffer& b = p->toPreview->buffer();
                const image::ImageView o = p->toPreview->output();
                b.beginCpuAccess();
                p->preview->push(b.data(), o.wstride * image::bytesPerPixel(o.format));
                b.endCpuAccess();
            }

            // Phát lại: vẽ kết quả nhận diện GẦN NHẤT (NPU chạy song song nên có thể trễ 1-2 khung)
            if (p->stream) {
                std::vector<detect::Detection> dets;
                {
                    std::lock_guard<std::mutex> lk(p->detMu);
                    dets = p->lastDets;
                }
                const std::string info = "FPS " + std::to_string(p->outFps.load()) +
                                         (p->detector ? "  NPU " + std::to_string(p->npuFps.load()) : "");
                p->stream->push(v, d.ptsNs, dets, info);
            }

            if (p->snapshotDone) return;
            p->snapshotDone = true;
            camera::logLine("[" + name + "] khung đầu tiên: " +
                            std::to_string(d.width) + "x" + std::to_string(d.height) +
                            " NV12 fd=" + std::to_string(d.fd) +
                            (okPrev ? "  RGA preview " + std::to_string(p->toPreview->lastMs()) + " ms" : "") +
                            (p->detector ? "  RGA model " + std::to_string(p->detector->lastRgaMs()) + " ms" : ""));
            if (snapshotDir) saveSnapshot(snapshotDir, name, d, *p);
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
        r->src->start([p](const camera::EncodedFrame& f) {
            p->frames++;
            p->bytes += f.data.size();
            if (f.keyframe) p->keyframes++;
            p->worker->submit(f);   // copy vào hàng đợi, không chặn
        });
        running.push_back(std::move(r));
    }

    if (running.empty()) {
        camera::logLine("không có camera nào chạy được, thoát", true);
        return 1;
    }

    // ---------- 5. Mỗi giây in thống kê cho tới khi Ctrl+C ----------
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        for (auto& r : running) {
            // exchange(0): lấy giá trị đếm được trong 1 giây vừa qua và reset về 0
            // trong một thao tác, không lỡ khung nào do luồng khác đang cộng song song
            uint64_t f = r->frames.exchange(0);
            uint64_t k = r->keyframes.exchange(0);
            uint64_t b = r->bytes.exchange(0);
            uint64_t d = r->decoded.exchange(0);
            uint64_t rgaUs = r->rgaUs.exchange(0);
            uint64_t rgaN  = r->rgaCount.exchange(0);
            uint64_t drop  = r->worker->takeDropped();
            size_t   qMax  = r->worker->takeMaxDepth();
            // Thời gian RGA trung bình mỗi khung (tất cả ảnh resize), 1 chữ số thập phân
            char rga[16];
            std::snprintf(rga, sizeof(rga), "%.1f", rgaN ? rgaUs / 1000.0 / rgaN : 0.0);
            // online = đang nhận khung; OFFLINE = đang chờ / đang kết nối lại
            // pkt  = số gói nén nhận được / giây (có thể gồm cả gói chỉ chứa SEI)
            // dec  = số khung giải mã ra ảnh / giây = fps THẬT của camera
            // rga  = ms RGA trung bình / khung (preview + ảnh vào model)
            // q    = số khung nhiều nhất đang chờ trong hàng đợi giải mã (0-3 là theo kịp)
            // drop = số khung nén bị bỏ vì luồng giải mã không theo kịp
            std::string line = "[" + r->src->config().name + "] " +
                               (r->src->connected() ? "online " : "OFFLINE ") +
                               "pkt=" + std::to_string(f) + "  dec=" + std::to_string(d) + " fps  " +
                               "rga=" + rga + " ms  q=" + std::to_string(qMax) +
                               " drop=" + std::to_string(drop) + "  " +
                               std::to_string(b * 8 / 1000) + " kbit/s  key=" + std::to_string(k) +
                               "  reconnect=" + std::to_string(r->src->reconnects());
            camera::logLine(line);

            // npu = số lần nhận diện / giây, ms trung bình mỗi lần, skip = ảnh bị thay
            // trước khi NPU kịp lấy (NPU chậm hơn camera), rồi các vật thể thấy lần gần nhất
            if (r->detector) {
                uint64_t n = r->detector->takeDone();
                uint64_t us = r->detector->takeNpuUs();
                uint64_t skip = r->detector->takeDropped();
                r->npuFps = n;
                char npu[16];
                std::snprintf(npu, sizeof(npu), "%.1f", n ? us / 1000.0 / n : 0.0);
                std::string objs;
                {
                    std::lock_guard<std::mutex> lk(r->detMu);
                    objs = summarize(r->lastDets);
                }
                camera::logLine("[" + r->src->config().name + "]   npu=" + std::to_string(n) + " fps  " +
                                npu + " ms  skip=" + std::to_string(skip) + "  thấy: " + objs);
            }

            // out = số khung phát / giây, ms mỗi khung (RGA + vẽ + mã hóa), bitrate thật
            if (r->stream) {
                uint64_t n = r->stream->takeFrames();
                uint64_t us = r->stream->takeUs();
                uint64_t ob = r->stream->takeBytes();
                r->outFps = n;
                char ms[16];
                std::snprintf(ms, sizeof(ms), "%.1f", n ? us / 1000.0 / n : 0.0);
                camera::logLine("[" + r->src->config().name + "]   out=" + std::to_string(n) + " fps  " + ms +
                                " ms  " + std::to_string(ob * 8 / 1000) + " kbit/s  " +
                                (r->stream->connected() ? "đang phát " + r->stream->url() : "chưa nối được server"));
            }
        }
    }

    camera::logLine("đang dừng...");
    running.clear();   // hủy Running: src → worker → stream → detector → preview (xem thứ tự trong struct)
    return 0;
}
