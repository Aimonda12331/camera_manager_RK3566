#pragma once

// =============================================================================
// web_server.hpp - Giao diện web + API cho CameraManager (cpp-httplib, luồng riêng)
//
//   GET    /                          trang web (thư mục web/)
//   GET    /api/state                 cấu hình + số đo các camera (JSON, không có mật khẩu)
//   GET    /api/events                log trực tiếp (Server-Sent Events)
//   POST   /api/npu                   xung nhịp NPU (mhz, 0 = tự động), lưu vào cameras.yaml
//   GET    /api/history               các ngày có sự kiện     GET /api/history/:date  sự kiện 1 ngày
//   GET    /api/storage               nơi lưu sự kiện + các ổ chọn được
//   POST   /api/storage               đổi ổ / số ngày giữ / dung lượng tối đa (dir, keep_days, max_mb)
//   GET    /api/system                nhiệt độ, CPU, RAM, thẻ nhớ, tần số (thẻ Hệ thống)
//   POST   /api/cameras               thêm / sửa camera (form-data)
//   POST   /api/cameras/:name/enable  bật      POST /api/cameras/:name/disable  tắt
//   DELETE /api/cameras/:name         xoá khỏi cấu hình
//   POST   /api/models                thêm / sửa model (form-data; có file .rknn / nhãn mới thì thay)
//   DELETE /api/models/:name          bỏ model (xoá file nếu nằm trong thư mục models/)
//
// Chưa có đăng nhập: ai vào được cổng này đều xem / sửa được cấu hình.
// =============================================================================

#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app/camera_manager.hpp"
#include "app/event_log.hpp"
#include "app/event_store.hpp"

namespace httplib { class Server; }

namespace app {

class WebServer {
public:
    // Ném lỗi nếu không mở được cổng
    WebServer(CameraManager& mgr, EventLog& log, EventStore& store, std::string webDir, std::string modelsDir,
              int port);
    ~WebServer();   // dừng server, chờ luồng

    WebServer(const WebServer&) = delete;
    WebServer& operator=(const WebServer&) = delete;

private:
    void routes();
    std::string freshPath(const std::string& name, const char* ext) const;
    void removeFiles(const std::vector<std::string>& files) const;

    CameraManager& mgr_;
    EventLog& log_;
    EventStore& store_;
    const std::string webDir_, modelsDir_;
    std::unique_ptr<httplib::Server> svr_;
    std::thread thread_;
};

}  // namespace app
