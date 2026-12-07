#pragma once

#include <string>
#include <vector>

namespace camera {
    enum class SourceType {
        Rtsp,
        Usb
    };

    struct CameraConfig {
        std::string name;
        SourceType type = SourceType::Rtsp;
        bool enabled = true;

        // --- rtsp ---
        std::string url, username, password;
        std::string codec = "h265";     // h264 | h265
        int latencyMs = 200;

        // --- usb ---
        std::string device = "/dev/video0";
        std::string format = "mjpeg";   // mjpeg | yuyv
        int width = 1280, height = 720, fps = 30;

        // --- nhận diện ---
        std::string model;              // tên model trong mục 'models', rỗng = không nhận diện

        std::string fullUrl() const;
        std::string maskedUrl() const;
    };

    // Một model nhận diện khai báo trong mục 'models'. Nhiều camera dùng chung được.
    struct ModelConfig {
        std::string name;               // tên để camera tham chiếu (trường 'model' của camera)
        std::string type;               // loại model, vd "yolov5" (factory trong detect/ kiểm tra)
        std::string path;               // file .rknn
        std::string labels;             // file nhãn, mỗi dòng 1 lớp (rỗng = in số lớp)
        float conf = 0.25f;             // ngưỡng điểm 0..1
        float nms  = 0.45f;             // ngưỡng NMS (IoU) 0..1
    };

    // Toàn bộ file cấu hình
    struct AppConfig {
        std::vector<ModelConfig> models;    // có thể rỗng (không camera nào nhận diện)
        std::vector<CameraConfig> cameras;
    };

    AppConfig loadAppConfig(const std::string& path);

    // Giữ lại cho code cũ: chỉ trả về danh sách camera
    std::vector<CameraConfig> loadCameraConfig(const std::string& path);

}   // namespace camera 