#pragma once

// =============================================================================
// npu_freq.hpp - Đặt xung nhịp NPU qua devfreq (/sys/class/devfreq/<...>.npu)
//
// Giữ nguyên bộ điều chỉnh của driver (rknpu_ondemand), chỉ ghi min_freq / max_freq:
//   cố định X MHz : min = max = X
//   tự động (0)   : min = mức thấp nhất, max = mức cao nhất (driver tự chọn)
// Hai file này mặc định chỉ root ghi được → cần luật udev cho nhóm video (xem README).
// =============================================================================

#include <string>
#include <vector>

namespace app {

std::vector<int> npuFreqsMhz();        // các mức NPU hỗ trợ (MHz), rỗng = máy không có NPU devfreq
std::string setNpuMhz(int mhz);        // 0 = tự động. Trả về "" nếu được, ngược lại là câu báo lỗi

}  // namespace app
