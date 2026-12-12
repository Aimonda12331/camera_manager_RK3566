#pragma once
#include <unistd.h>

#include <cerrno>
#include <functional>
#include <string>

namespace camera {
    // Nơi nhận thêm mỗi dòng log (vd giao diện web). Đặt 1 lần lúc khởi động,
    // trước khi tạo luồng, và bỏ (= nullptr) sau khi mọi luồng đã dừng.
    using LogSink = std::function<void(const std::string& msg, bool error)>;
    inline LogSink& logSink() {
        static LogSink sink;
        return sink;
    }

    // In 1 dòng ra terminal + gửi cho logSink (web, lưu sự kiện).
    // toSink = false: chỉ in ra terminal (vd dòng thống kê mỗi giây)
    //
    // KHÔNG khoá chung: mỗi dòng ghi bằng MỘT lệnh write() nên các luồng in cùng lúc
    // không bị lẫn chữ vào nhau. Nếu terminal chậm / bị tạm dừng (SSH, lỡ bấm Ctrl+S)
    // thì chỉ luồng đang in phải chờ, các luồng khác (NPU, giải mã...) không bị kéo theo.
    // logSink tự khoá bên trong (EventLog, EventStore).
    inline void logLine(const std::string& msg, bool error = false, bool toSink = true) {
        const std::string line = msg + '\n';
        const int fd = error ? STDERR_FILENO : STDOUT_FILENO;
        for (size_t off = 0; off < line.size();) {   // write() có thể ghi thiếu, ghi nốt phần còn lại
            const ssize_t n = ::write(fd, line.data() + off, line.size() - off);
            if (n < 0 && errno == EINTR) continue;   // bị tín hiệu (Ctrl+C) cắt ngang: ghi lại
            if (n <= 0) break;                       // terminal đã đóng: bỏ qua, chương trình vẫn chạy
            off += static_cast<size_t>(n);
        }
        if (toSink && logSink()) logSink()(msg, error);
    }
}
