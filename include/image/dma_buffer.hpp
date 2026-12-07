#pragma once

// =============================================================================
// dma_buffer.hpp - Bộ nhớ dma-buf cấp phát từ /dev/dma_heap
//
// dma-buf là vùng nhớ mà nhiều phần cứng (MPP, RGA, NPU) cùng truy cập được qua
// một "fd". Truyền fd thay vì copy dữ liệu → zero-copy giữa các khối phần cứng.
//
//   MPP (decode) ──fd──► RGA (resize) ──fd──► NPU (YOLO)
//
// CPU cũng đọc/ghi được qua data() (đã mmap), nhưng vì bộ nhớ có cache nên phải
// bọc lần truy cập bằng beginCpuAccess() / endCpuAccess() để thấy dữ liệu mới
// nhất mà phần cứng vừa ghi (và để phần cứng thấy dữ liệu CPU vừa ghi).
// =============================================================================

#include <cstddef>
#include <cstdint>

namespace image {

class DmaBuffer {
public:
    DmaBuffer() = default;
    // Cấp phát size byte. Ném std::runtime_error nếu lỗi.
    // Mặc định heap "system-dma32": vùng nhớ dưới 4 GB, vì RGA2 trên RK3566
    // chỉ truy cập được địa chỉ 32 bit.
    explicit DmaBuffer(size_t size, const char* heap = "/dev/dma_heap/system-dma32");
    ~DmaBuffer();

    // Giữ fd và vùng mmap → cấm copy, cho phép move
    DmaBuffer(const DmaBuffer&) = delete;
    DmaBuffer& operator=(const DmaBuffer&) = delete;
    DmaBuffer(DmaBuffer&& o) noexcept;
    DmaBuffer& operator=(DmaBuffer&& o) noexcept;

    int fd() const { return fd_; }
    uint8_t* data() const { return data_; }
    size_t size() const { return size_; }
    bool valid() const { return fd_ >= 0; }

    // CPU sắp đọc (write=false) hoặc ghi (write=true) → đồng bộ cache
    void beginCpuAccess(bool write = false) const;
    void endCpuAccess(bool write = false) const;

private:
    void release();

    int fd_ = -1;
    uint8_t* data_ = nullptr;
    size_t size_ = 0;
};

}  // namespace image
