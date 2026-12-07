#pragma once

// Header nội bộ của detect/: hàm tạo của từng loại model, chỉ factory dùng.
// Thêm model mới: khai báo makeXxx ở đây + viết xxx_detector.cpp + đăng ký trong factory.

#include <memory>

#include "detect/detector.hpp"

namespace detect {

std::unique_ptr<Detector> makeYolov5(const camera::ModelConfig& cfg);
// std::unique_ptr<Detector> makeYolov8(const camera::ModelConfig& cfg);   // (sau)

}  // namespace detect
