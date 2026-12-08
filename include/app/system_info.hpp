#pragma once

// =============================================================================
// system_info.hpp - Số đo của máy cho thẻ Hệ thống trên web (đọc /proc, /sys)
//
//   nhiệt độ (thermal_zone) · CPU % (/proc/stat) · RAM (/proc/meminfo)
//   thẻ nhớ (statvfs "/") · tần số NPU / bộ mã hoá / giải mã (devfreq) · thời gian chạy
//
// Tải NPU không có ở đây: debugfs của rknpu cần root, còn 'load' của devfreq luôn
// báo 100 → web tự ước tính từ số đo của từng camera (lần/giây × ms mỗi lần).
// =============================================================================

#include <string>

namespace app {

// JSON cho GET /api/system. CPU % tính từ lần gọi trước tới lần này
// (lần gọi đầu: trung bình từ lúc bật máy).
std::string systemJson();

}  // namespace app
