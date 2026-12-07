// =============================================================================
// detect_image - Chạy 1 model trong cameras.yaml trên 1 ảnh NV12, in các vật thể
//
// Dùng để kiểm tra model (nhất là khi thêm loại model mới) mà không cần camera.
// Đi đúng đường của chương trình chính: NV12 (dma-buf) → RGA → NPU → Detector.
//
//   ffmpeg -i bus.jpg -vf "pad=ceil(iw/16)*16:ceil(ih/2)*2" -pix_fmt nv12 -f rawvideo /tmp/bus.nv12
//   ./build/detect_image config/cameras.yaml coco /tmp/bus.nv12 810 1080
//
// width/height: kích thước ảnh thật; dòng trong file rộng = width làm tròn lên bội 16.
// =============================================================================

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "camera/camera_config.hpp"
#include "detect/detector.hpp"
#include "image/dma_buffer.hpp"
#include "image/rga_resizer.hpp"

int main(int argc, char* argv[]) {
    if (argc < 6) {
        std::fprintf(stderr, "cách dùng: %s <config.yaml> <tên model> <ảnh.nv12> <width> <height>\n", argv[0]);
        return 2;
    }
    try {
        const camera::AppConfig app = camera::loadAppConfig(argv[1]);
        const camera::ModelConfig* mc = nullptr;
        for (const auto& m : app.models) if (m.name == argv[2]) mc = &m;
        if (!mc) throw std::runtime_error(std::string("không có model '") + argv[2] + "' trong config");

        const int w = std::atoi(argv[4]), h = std::atoi(argv[5]);
        const int ws = (w + 15) / 16 * 16, hs = (h + 1) / 2 * 2;

        std::ifstream f(argv[3], std::ios::binary);
        std::vector<char> raw((std::istreambuf_iterator<char>(f)), {});
        const size_t need = static_cast<size_t>(ws) * hs * 3 / 2;
        if (raw.size() < need)
            throw std::runtime_error("file NV12 nhỏ hơn " + std::to_string(need) + " byte (đúng width/height chưa?)");

        // Ảnh nguồn vào dma-buf, giống buffer MPP
        image::DmaBuffer src(need);
        src.beginCpuAccess(true);
        std::memcpy(src.data(), raw.data(), need);
        src.endCpuAccess(true);

        auto det = detect::createDetector(*mc);
        const detect::InputSpec in = det->input();
        image::RgaResizer rga(in.width, in.height, in.format, in.fit);

        image::ImageView v;
        v.fd = src.fd();
        v.width = w;
        v.height = h;
        v.wstride = ws;
        v.hstride = hs;
        v.format = image::PixelFormat::NV12;
        if (!rga.process(v)) throw std::runtime_error("RGA lỗi");

        detect::InputMapping map{w, h, rga.rectX(), rga.rectY(), rga.rectW(), rga.rectH()};
        auto dets = det->detect(rga.buffer(), map);   // lần đầu (khởi động NPU)
        dets = det->detect(rga.buffer(), map);

        std::printf("%zu vật thể:\n", dets.size());
        for (const auto& d : dets)
            std::printf("  %-12s %.2f  (%4.0f, %4.0f) - (%4.0f, %4.0f)\n",
                        d.label.empty() ? ("#" + std::to_string(d.classId)).c_str() : d.label.c_str(),
                        d.score, d.x1, d.y1, d.x2, d.y2);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "lỗi: %s\n", e.what());
        return 1;
    }
    return 0;
}
