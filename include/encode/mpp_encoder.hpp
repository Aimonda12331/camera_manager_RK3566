#pragma once

// =============================================================================
// mpp_encoder.hpp - Mã hóa H.264 bằng phần cứng Rockchip MPP (VEPU)
//
//   ảnh NV12 (dma-buf fd) ──encode()──► gói H.264 byte-stream (có start code)
//
// - Nhận ảnh qua fd: RGA ghi, bộ mã hóa đọc thẳng, CPU không copy.
// - Kèm SPS/PPS trước MỖI khung IDR → người xem vào giữa chừng vẫn xem được ngay.
// - Không phụ thuộc GStreamer hay module khác (giống decode/).
// Mỗi MppEncoder chỉ được gọi từ MỘT luồng.
// =============================================================================

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>

namespace encode {

struct EncoderConfig {
    int width = 1280, height = 720;          // kích thước ảnh
    int horStride = 1280, verStride = 720;   // kích thước trong bộ nhớ (căn lề 16)
    int fps = 15;                            // fps dự kiến (bộ điều khiển bitrate tự theo fps thật)
    int bitrateKbps = 2000;
    int gopSeconds = 2;                      // 1 khung IDR mỗi N giây (người xem mới chờ tối đa N s)
};

class MppEncoder {
public:
    // data: 1 khung H.264 (Annex B). key: khung IDR. Chỉ hợp lệ trong callback.
    using PacketCallback = std::function<void(const uint8_t* data, size_t size, bool key, int64_t ptsNs)>;

    explicit MppEncoder(const EncoderConfig& cfg);   // ném std::runtime_error nếu lỗi
    ~MppEncoder();

    MppEncoder(const MppEncoder&) = delete;
    MppEncoder& operator=(const MppEncoder&) = delete;

    // Mã hóa 1 ảnh NV12 trong dma-buf (fd, size byte). Gọi cb với gói ra. false nếu lỗi.
    bool encode(int fd, size_t size, int64_t ptsNs, const PacketCallback& cb);

    // Khung tiếp theo sẽ là IDR (vd khi người xem / server vừa kết nối lại)
    void requestKeyframe();

    const EncoderConfig& config() const { return cfg_; }

private:
    void* importFd(int fd, size_t size);   // MppBuffer của fd, import 1 lần rồi dùng lại

    EncoderConfig cfg_;
    void* ctx_ = nullptr;      // MppCtx
    void* mpi_ = nullptr;      // MppApi*
    void* encCfg_ = nullptr;   // MppEncCfg
    std::map<int, void*> buffers_;   // fd → MppBuffer đã import
    bool loggedError_ = false;
};

}  // namespace encode
