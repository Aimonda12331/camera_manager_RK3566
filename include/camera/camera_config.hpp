#pragma once

#include <string>
#include <vector>

namespace camera {
    enum class SourceType {
        Rtsp,
        Usb
    };

    // Phát lại video đã vẽ khung (mã hóa H.264, đẩy lên RTSP server)
    struct StreamConfig {
        bool enabled = false;           // có mục 'stream' trong camera thì bật, phát lên <stream_server>/<tên camera>
        int width = 1280, height = 720; // kích thước video phát (chẵn)
        int fps = 15;                   // fps dự kiến (cho bộ điều khiển bitrate)
        int bitrateKbps = 2000;
    };

    struct CameraConfig {
        std::string name;
        SourceType type = SourceType::Rtsp;
        bool enabled = true;

        // --- rtsp ---
        std::string url, username, password;
        std::string passwordEnv;        // có = mật khẩu lấy từ biến môi trường này (giữ nguyên khi lưu)
        std::string codec = "h265";     // h264 | h265
        int latencyMs = 200;

        // --- usb ---
        std::string device = "/dev/video0";
        std::string format = "mjpeg";   // mjpeg | yuyv
        int width = 1280, height = 720, fps = 30;

        // --- nhận diện ---
        std::string model;              // tên model trong mục 'models', rỗng = không nhận diện

        // --- phát lại ---
        StreamConfig stream;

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
        std::vector<std::string> classes;   // chỉ giữ các lớp này (tên trong file nhãn), rỗng = tất cả
    };

    // Toàn bộ file cấu hình
    struct AppConfig {
        std::vector<ModelConfig> models;    // có thể rỗng (không camera nào nhận diện)
        std::vector<CameraConfig> cameras;
        std::string streamServer = "rtsp://127.0.0.1:8554";   // RTSP server nhận luồng phát (mediamtx)
    };

    AppConfig loadAppConfig(const std::string& path);

    // Ghi cấu hình ra file YAML (dùng khi sửa qua web). Chú thích '#' trong file cũ không giữ lại.
    void saveAppConfig(const std::string& path, const AppConfig& app);

}   // namespace camera 