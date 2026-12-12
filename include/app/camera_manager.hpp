#pragma once

// =============================================================================
// camera_manager.hpp - Giữ cấu hình + các camera đang chạy, cho web thay đổi lúc đang chạy
//
//   web (luồng HTTP) ──saveCamera / setEnabled / addModel ...──┐
//   main (mỗi giây)  ──tick()─────────────────────────────────┤  một mutex
//                                                               ▼
//          AppConfig ⇄ cameras.yaml + models/models.yaml     running_: tên → CameraPipeline
//
// Mọi thay đổi đi theo cùng một đường: tạo cấu hình mới → ghi file tạm → đọc lại
// bằng loadAppConfig() (kiểm tra y như lúc khởi động) → hợp lệ mới thay file thật
// (bản cũ chép sang .bak) → chỉ khởi động lại camera bị đổi, camera khác chạy tiếp.
// Tối đa kMaxRunning camera chạy cùng lúc.
// =============================================================================

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "app/event_store.hpp"
#include "camera/camera_config.hpp"
#include "detect/detector.hpp"
#include "pipeline/camera_pipeline.hpp"

namespace app {

class CameraManager {
public:
    static constexpr int kMaxRunning = 2;

    CameraManager(std::string configPath, std::string modelsPath, camera::AppConfig cfg,
                  pipeline::CameraPipeline::Options opt, EventStore& store);
    ~CameraManager();   // dừng mọi camera

    CameraManager(const CameraManager&) = delete;
    CameraManager& operator=(const CameraManager&) = delete;

    void startEnabled();      // lúc khởi động: chạy các camera enabled (tối đa kMaxRunning)
    int runningCount() const;
    void tick();              // mỗi giây: thống kê từng camera đang chạy
    std::string stateJson() const;   // cấu hình + số đo cho web (không có mật khẩu)

    // Các thao tác từ web. Trả về "" nếu thành công, ngược lại là câu báo lỗi.
    // original: tên camera đang sửa ("" = thêm mới). keepPassword: giữ mật khẩu cũ.
    std::string saveCamera(const std::string& original, camera::CameraConfig c, bool keepPassword);
    std::string setEnabled(const std::string& name, bool on);
    std::string removeCamera(const std::string& name);
    // Model: file .rknn / nhãn đã nằm sẵn ở m.path / m.labels. Nạp thử lên NPU trước khi nhận.
    // oldFiles: các file model cũ không còn dùng nữa (web xoá nếu nằm trong models/).
    std::string addModel(const camera::ModelConfig& m);
    // Sửa model cùng tên. m.path / m.labels rỗng = giữ file cũ. Camera đang dùng model tự chạy lại.
    std::string updateModel(camera::ModelConfig m, std::vector<std::string>* oldFiles);
    std::string removeModel(const std::string& name, std::vector<std::string>* oldFiles);
    // Xung nhịp NPU (MHz, 0 = tự động): đặt lên NPU trước, được mới ghi vào cameras.yaml
    std::string setNpu(int mhz);
    // Nơi lưu sự kiện + giới hạn. e.dir phải là thư mục của một ổ trong storageMounts()
    // (web không được chọn đường dẫn tuỳ ý); thư mục mặc định ghi vào cấu hình là "".
    std::string setEvents(camera::EventsConfig e);
    // Thay toàn bộ vùng cảnh báo của một camera; camera đang chạy áp dụng ngay, không khởi động lại
    std::string setZones(const std::string& name, std::vector<camera::ZoneConfig> zones, bool zonesOnly);

private:
    std::string commitLocked(const camera::AppConfig& next, bool modelsChanged);
    void startLocked(const camera::CameraConfig& c);
    void stopLocked(const std::string& name);
    detect::Detector* modelLocked(const std::string& name);
    const camera::CameraConfig* findLocked(const std::string& name) const;

    mutable std::mutex mu_;
    const std::string path_;         // cameras.yaml
    const std::string modelsPath_;   // models/models.yaml
    camera::AppConfig cfg_;
    const pipeline::CameraPipeline::Options opt_;
    EventStore& store_;

    std::map<std::string, std::string> errors_;   // lỗi lần chạy gần nhất của từng camera

    // models_ khai báo TRƯỚC running_: hủy sau, mọi camera (dùng bản clone) đã dừng
    std::map<std::string, std::unique_ptr<detect::Detector>> models_;   // nullptr = nạp lỗi
    std::map<std::string, std::unique_ptr<pipeline::CameraPipeline>> running_;
};

}  // namespace app
