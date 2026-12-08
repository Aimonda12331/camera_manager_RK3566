#pragma once

// =============================================================================
// event_log.hpp - Giữ các dòng log gần nhất cho khung log trên web
//
//   camera::logLine() ──push()──► [300 dòng gần nhất, mỗi dòng có id tăng dần]
//                                        │
//   trình duyệt (SSE) ◄──waitAfter(id)───┘  chờ tới khi có dòng mới hơn id
// =============================================================================

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace app {

class EventLog {
public:
    struct Event {
        uint64_t id;
        std::string time;   // "21:40:12"
        std::string text;
        bool error;
    };

    // Gọi từ mọi luồng (qua camera::logSink). Không được gọi logLine() bên trong.
    void push(const std::string& text, bool error) {
        char buf[16];
        const std::time_t t = std::time(nullptr);
        std::tm tm {};
        localtime_r(&t, &tm);
        std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm);
        {
            std::lock_guard<std::mutex> lk(mu_);
            events_.push_back({nextId_++, buf, text, error});
            if (events_.size() > kKeep) events_.pop_front();
        }
        cv_.notify_all();
    }

    // Các dòng có id > after. Chưa có thì chờ tối đa timeout (rỗng = hết giờ hoặc đã close()).
    std::vector<Event> waitAfter(uint64_t after, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, timeout, [&] { return closed_ || (!events_.empty() && events_.back().id > after); });
        std::vector<Event> out;
        if (closed_) return out;
        for (const auto& e : events_)
            if (e.id > after) out.push_back(e);
        return out;
    }

    // Đánh thức mọi trình duyệt đang chờ để server tắt được ngay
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

private:
    static constexpr size_t kKeep = 300;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Event> events_;
    uint64_t nextId_ = 1;
    bool closed_ = false;
};

}  // namespace app
