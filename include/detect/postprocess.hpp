#pragma once

// =============================================================================
// postprocess.hpp - Các bước sau model dùng chung cho mọi Detector
// =============================================================================

#include <cstdint>
#include <string>
#include <vector>

#include "detect/detector.hpp"

namespace detect {

// Đọc file nhãn: mỗi dòng 1 tên lớp. path rỗng → danh sách rỗng.
// Ném std::runtime_error nếu có path mà không mở được.
std::vector<std::string> loadLabels(const std::string& path);

// NMS theo từng lớp: bỏ các khung trùng (IoU > iouThreshold) với khung điểm cao hơn cùng lớp.
// Trả về danh sách đã sắp xếp theo điểm giảm dần.
std::vector<Detection> nms(std::vector<Detection> dets, float iouThreshold);

// Kẹp khung vào trong ảnh gốc (w x h)
void clampToImage(Detection& d, int w, int h);

// Màu cố định cho mỗi lớp (0xRRGGBB), dùng chung cho preview và video phát lại
uint32_t classColor(int classId);

// Gắn tên lớp từ labels (giữ rỗng nếu classId ngoài danh sách)
void applyLabels(std::vector<Detection>& dets, const std::vector<std::string>& labels);

// Ném std::runtime_error nếu có tên trong classes không có trong labels (gõ sai tên lớp)
void checkClasses(const std::vector<std::string>& classes, const std::vector<std::string>& labels);

// Chỉ giữ vật thể có label nằm trong classes. classes rỗng = giữ tất cả.
void keepClasses(std::vector<Detection>& dets, const std::vector<std::string>& classes);

}  // namespace detect
