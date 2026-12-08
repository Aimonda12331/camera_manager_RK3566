#pragma once

// =============================================================================
// detector.hpp - Giao diện chung cho mọi model nhận diện
//
//   DetectWorker (luồng NPU) ──► Detector* ──► Yolov5Detector | (sau) Yolov8Detector | ...
//                                                  │
//                                                  └─► RknnModel (code chung cho mọi .rknn)
//
// Phần còn lại của chương trình chỉ biết tới Detector, Detection, InputSpec và
// createDetector(). Thêm model mới:
//   1. Viết src/detect/xxx_detector.cpp: lớp con của Detector, chỉ cần
//      input() + detect() (phần giải output của model thành danh sách khung).
//   2. Thêm 1 dòng {"xxx", makeXxx} vào bảng trong detector_factory.cpp.
//   3. Khai báo model trong cameras.yaml với 'type: xxx'.
// =============================================================================

#include <memory>
#include <string>
#include <vector>

#include "camera/camera_config.hpp"
#include "image/dma_buffer.hpp"
#include "image/rga_resizer.hpp"

namespace detect {

// Một vật thể tìm được. Tọa độ theo ẢNH GỐC (vd 2560x1440), góc trên trái → dưới phải.
struct Detection {
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    float score = 0;        // 0..1
    int classId = -1;
    std::string label;      // tên lớp từ file nhãn ("person", "car"...), rỗng nếu không có
};

// Model cần ảnh vào như thế nào. Phần RGA tạo ảnh theo đúng spec này,
// nên model 320x320 hay 416x416 cũng dùng được mà không sửa chỗ khác.
struct InputSpec {
    int width = 0;
    int height = 0;
    image::PixelFormat format = image::PixelFormat::RGB888;
    image::Fit fit = image::Fit::Letterbox;
};

// Ảnh vào model được tạo từ ảnh gốc thế nào: ảnh gốc srcW x srcH được thu vào
// vùng (rectX, rectY, rectW, rectH) của ảnh vào model. Dùng để đổi tọa độ ngược lại.
struct InputMapping {
    int srcW = 0, srcH = 0;
    int rectX = 0, rectY = 0, rectW = 0, rectH = 0;

    float toSrcX(float x) const { return (x - rectX) * srcW / rectW; }
    float toSrcY(float y) const { return (y - rectY) * srcH / rectH; }
};

class Detector {
public:
    explicit Detector(camera::ModelConfig cfg) : cfg_(std::move(cfg)) {}
    virtual ~Detector() = default;

    Detector(const Detector&) = delete;
    Detector& operator=(const Detector&) = delete;

    // Kích thước / định dạng ảnh model cần (đọc từ chính file model)
    virtual InputSpec input() const = 0;

    // Chạy model trên 1 ảnh đúng input(), trả về các vật thể (tọa độ ảnh gốc).
    // Chỉ gọi từ MỘT luồng cho mỗi Detector.
    virtual std::vector<Detection> detect(const image::DmaBuffer& in, const InputMapping& map) = 0;

    // Tạo Detector mới dùng chung trọng số (rknn_dup_context) cho camera / luồng khác
    virtual std::unique_ptr<Detector> clone() const = 0;

    const camera::ModelConfig& config() const { return cfg_; }

protected:
    camera::ModelConfig cfg_;
};

// Tạo Detector theo cfg.type. Ném std::runtime_error nếu loại chưa hỗ trợ
// hoặc không nạp được model.
std::unique_ptr<Detector> createDetector(const camera::ModelConfig& cfg);

// Các giá trị 'type' createDetector() nhận (để giao diện web cho chọn)
std::vector<std::string> detectorTypes();

}  // namespace detect
