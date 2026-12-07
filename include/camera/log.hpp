#pragma once
#include <iostream>
#include <mutex>
#include <string>

namespace camera {
    // Nhiều luồng cùng in -> phải khóa nếu ko sẽ lần vào nhau
    inline void logLine(const std::string& msg, bool error = false) {
        static std::mutex mu;
        std::lock_guard<std::mutex> lock(mu);
        (error ? std::cerr : std::cout) << msg << std::endl;
    }
}