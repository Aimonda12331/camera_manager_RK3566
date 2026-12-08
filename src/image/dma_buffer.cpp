// =============================================================================
// dma_buffer.cpp - Cấp phát dma-buf từ dma-heap của kernel
//
//   open("/dev/dma_heap/system-dma32")
//        │ ioctl(DMA_HEAP_IOCTL_ALLOC, len)
//        ▼
//   fd (dma-buf) ──mmap──► data_ (CPU đọc/ghi được)
// =============================================================================

#include "image/dma_buffer.hpp"

#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

namespace image {

DmaBuffer::DmaBuffer(size_t size) {
    const char* heap = "/dev/dma_heap/system-dma32";
    int heapFd = ::open(heap, O_RDWR | O_CLOEXEC);
    if (heapFd < 0)
        throw std::runtime_error(std::string("DmaBuffer: không mở được ") + heap + ": " +
                                 std::strerror(errno) + " (user có trong nhóm video không?)");

    dma_heap_allocation_data alloc{};
    alloc.len      = size;
    alloc.fd_flags = O_RDWR | O_CLOEXEC;   // fd trả về đọc/ghi được, tự đóng khi exec
    int ret = ::ioctl(heapFd, DMA_HEAP_IOCTL_ALLOC, &alloc);
    ::close(heapFd);   // fd của heap chỉ cần để cấp phát, dma-buf vẫn sống độc lập
    if (ret < 0)
        throw std::runtime_error("DmaBuffer: cấp phát " + std::to_string(size) + " byte lỗi: " +
                                 std::strerror(errno));

    fd_   = static_cast<int>(alloc.fd);
    size_ = size;

    void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (p == MAP_FAILED) {
        int e = errno;
        release();
        throw std::runtime_error(std::string("DmaBuffer: mmap lỗi: ") + std::strerror(e));
    }
    data_ = static_cast<uint8_t*>(p);
}

DmaBuffer::~DmaBuffer() { release(); }

DmaBuffer::DmaBuffer(DmaBuffer&& o) noexcept
    : fd_(std::exchange(o.fd_, -1)),
      data_(std::exchange(o.data_, nullptr)),
      size_(std::exchange(o.size_, 0)) {}

DmaBuffer& DmaBuffer::operator=(DmaBuffer&& o) noexcept {
    if (this != &o) {
        release();
        fd_   = std::exchange(o.fd_, -1);
        data_ = std::exchange(o.data_, nullptr);
        size_ = std::exchange(o.size_, 0);
    }
    return *this;
}

void DmaBuffer::release() {
    if (data_) ::munmap(data_, size_);
    if (fd_ >= 0) ::close(fd_);
    data_ = nullptr;
    fd_   = -1;
    size_ = 0;
}

// DMA_BUF_IOCTL_SYNC: báo kernel CPU bắt đầu / kết thúc truy cập.
//   START + READ : bỏ cache cũ → CPU đọc được dữ liệu phần cứng vừa ghi
//   END   + WRITE: đẩy cache ra RAM → phần cứng thấy dữ liệu CPU vừa ghi
void DmaBuffer::beginCpuAccess(bool write) const {
    if (fd_ < 0) return;
    dma_buf_sync s{};
    s.flags = DMA_BUF_SYNC_START | (write ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ);
    ::ioctl(fd_, DMA_BUF_IOCTL_SYNC, &s);
}

void DmaBuffer::endCpuAccess(bool write) const {
    if (fd_ < 0) return;
    dma_buf_sync s{};
    s.flags = DMA_BUF_SYNC_END | (write ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ);
    ::ioctl(fd_, DMA_BUF_IOCTL_SYNC, &s);
}

}  // namespace image
