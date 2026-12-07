#pragma once

#include <cstdint>
#include <vector>

namespace camera {

// Một khung đã mã hóa (H.264/H.265 access unit), chưa giải mã
struct EncodedFrame {
    std::vector<uint8_t> data;   // byte-stream, có start code 00 00 00 01
    int64_t ptsNs = -1;          // thời điểm hiển thị (nano giây), -1 = không có
    bool keyframe = false;       // true = khung I (giải mã được độc lập)
};

}  // namespace camera