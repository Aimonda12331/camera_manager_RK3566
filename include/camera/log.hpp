#pragma once
#include <functional>
#include <iostream>
#include <mutex>
#include <string>

namespace camera {
    // Nơi nhận thêm mỗi dòng log (vd giao diện web). Đặt 1 lần lúc khởi động,
    // trước khi tạo luồng, và bỏ (= nullptr) sau khi mọi luồng đã dừng.
    using LogSink = std::function<void(const std::string& msg, bool error)>;
    inline LogSink& logSink() {
        static LogSink sink;
        return sink;
    }

    // Nhiều luồng cùng in -> phải khóa nếu ko sẽ lần vào nhau
    // toSink = false: chỉ in ra terminal (vd dòng thống kê mỗi giây)
    inline void logLine(const std::string& msg, bool error = false, bool toSink = true) {
        static std::mutex mu;
        std::lock_guard<std::mutex> lock(mu);
        (error ? std::cerr : std::cout) << msg << std::endl;
        if (toSink && logSink()) logSink()(msg, error);
    }
}
