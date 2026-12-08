#pragma once

// =============================================================================
// camera_manager.hpp - Giữ cấu hình + các camera đang chạy, cho web thay đổi lúc đang chạy
//
//   web (luồng HTTP) ──saveCamera / setEnabled / addModel ...──┐
//   main (mỗi giây)  ──tick()─────────────────────────────────┤  một mutex
//                                                               ▼
//                      AppConfig ⇄ cameras.yaml     running_: tên → CameraPipeline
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

#include "camera/camera_config.hpp"
#include "detect/detector.hpp"
#include "pipeline/camera_pipeline.hpp"

namespace app {

class CameraManager {
public:
    static constexpr int kMaxRunning = 2;

    CameraManager(std::string configPath, camera::AppConfig cfg, pipeline::CameraPipeline::Options opt);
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
    std::string addModel(const camera::ModelConfig& m);   // file đã nằm sẵn ở m.path
    std::string removeModel(const std::string& name, std::string* path);   // path: file .rknn đã bỏ

private:
    std::string commitLocked(const camera::AppConfig& next);
    void startLocked(const camera::CameraConfig& c);
    void stopLocked(const std::string& name);
    detect::Detector* modelLocked(const std::string& name);
    const camera::CameraConfig* findLocked(const std::string& name) const;

    mutable std::mutex mu_;
    const std::string path_;
    camera::AppConfig cfg_;
    const pipeline::CameraPipeline::Options opt_;

    std::map<std::string, std::string> errors_;   // lỗi lần chạy gần nhất của từng camera

    // models_ khai báo TRƯỚC running_: hủy sau, mọi camera (dùng bản clone) đã dừng
    std::map<std::string, std::unique_ptr<detect::Detector>> models_;   // nullptr = nạp lỗi
    std::map<std::string, std::unique_ptr<pipeline::CameraPipeline>> running_;
};

}  // namespace app
