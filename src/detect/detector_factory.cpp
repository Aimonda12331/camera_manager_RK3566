// =============================================================================
// detector_factory.cpp - Bảng "loại model" → hàm tạo Detector
//
// Dùng bảng viết tay thay vì tự đăng ký bằng biến static: trong thư viện tĩnh,
// linker có thể bỏ file không được tham chiếu, làm model "biến mất" âm thầm.
// =============================================================================

#include <functional>
#include <map>
#include <stdexcept>

#include "detect/detector.hpp"
#include "detectors.hpp"

namespace detect {

namespace {

using Maker = std::function<std::unique_ptr<Detector>(const camera::ModelConfig&)>;

const std::map<std::string, Maker>& makers() {
    static const std::map<std::string, Maker> m = {
        {"yolov5", makeYolov5},
        // {"yolov8", makeYolov8},   // thêm model mới: 1 dòng ở đây
    };
    return m;
}

}  // namespace

std::vector<std::string> supportedTypes() {
    std::vector<std::string> out;
    for (const auto& kv : makers()) out.push_back(kv.first);
    return out;
}

std::unique_ptr<Detector> createDetector(const camera::ModelConfig& cfg) {
    auto it = makers().find(cfg.type);
    if (it == makers().end()) {
        std::string list;
        for (const auto& t : supportedTypes()) list += (list.empty() ? "" : ", ") + t;
        throw std::runtime_error("model '" + cfg.name + "': type '" + cfg.type +
                                 "' chưa hỗ trợ, chỉ nhận: " + list);
    }
    return it->second(cfg);
}

}  // namespace detect
