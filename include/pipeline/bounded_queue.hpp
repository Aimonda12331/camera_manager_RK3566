#pragma once

// =============================================================================
// bounded_queue.hpp - Hàng đợi giới hạn số phần tử, dùng giữa 2 luồng
//
//   luồng ghi ──tryPush()──► [ a | b | c |   ] ──pop()──► luồng đọc
//                 (không chặn: đầy → trả về false)   (chờ tối đa timeout)
//
// - tryPush KHÔNG BAO GIỜ chặn: luồng nhận khung từ camera không được phép đứng chờ
//   luồng xử lý chậm. Đầy thì người gọi tự quyết định bỏ khung nào.
// - close(): báo luồng đọc thoát ngay, các phần tử còn lại bị bỏ.
// =============================================================================

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>

namespace pipeline {

template <typename T>
class BoundedQueue {
public:
    explicit BoundedQueue(size_t capacity) : cap_(capacity) {}

    BoundedQueue(const BoundedQueue&) = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;

    // Thêm vào cuối. false nếu hàng đợi đầy hoặc đã đóng (v không bị lấy mất).
    bool tryPush(T&& v) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (closed_ || q_.size() >= cap_) return false;
            q_.push_back(std::move(v));
            if (q_.size() > maxDepth_) maxDepth_ = q_.size();
        }
        cv_.notify_one();   // báo ngoài khóa: luồng đọc thức dậy là lấy được khóa ngay
        return true;
    }

    // Lấy phần tử đầu, chờ tối đa timeout. nullopt nếu hết giờ hoặc đã đóng.
    std::optional<T> pop(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, timeout, [this] { return closed_ || !q_.empty(); });
        if (closed_ || q_.empty()) return std::nullopt;
        T v = std::move(q_.front());
        q_.pop_front();
        return v;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    bool closed() const {
        std::lock_guard<std::mutex> lk(mu_);
        return closed_;
    }

    // Độ sâu lớn nhất từ lần gọi trước tới giờ (để in thống kê mỗi giây), rồi đặt lại
    size_t takeMaxDepth() {
        std::lock_guard<std::mutex> lk(mu_);
        size_t m = maxDepth_;
        maxDepth_ = q_.size();
        return m;
    }

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<T> q_;
    const size_t cap_;
    size_t maxDepth_ = 0;
    bool closed_ = false;
};

}  // namespace pipeline
