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

    // Vùng cảnh báo: đa giác trên ảnh camera. Tọa độ 0..1 theo ảnh gốc (không phụ thuộc độ phân giải).
    // Vật thể "vào vùng" theo rule:
    //   foot   : điểm giữa cạnh dưới khung (chỗ chân chạm đất) nằm trong vùng - camera nhìn xuống sân, cổng
    //   center : tâm khung nằm trong vùng
    //   touch  : khung chạm vùng (một phần vật thể lọt vào là đủ) - camera đặt gần, người bị cắt ở mép hình
    struct ZoneConfig {
        std::string name;
        bool enabled = true;
        std::string rule = "foot";
        std::vector<std::string> classes;               // chỉ báo các lớp này, rỗng = mọi lớp model trả về
        std::vector<std::pair<float, float>> points;    // 3..32 đỉnh (x, y)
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
        std::string model;              // tên model trong models.yaml, rỗng = không nhận diện

        // --- phát lại ---
        StreamConfig stream;

        // --- vùng cảnh báo ---
        std::vector<ZoneConfig> zones;
        bool zonesOnly = false;         // chỉ giữ vật thể trong vùng: ngoài vùng không vẽ, không ghi "phát hiện"

        std::string fullUrl() const;
        std::string maskedUrl() const;
    };

    // Một model nhận diện khai báo trong models/models.yaml. Nhiều camera dùng chung được.
    struct ModelConfig {
        std::string name;               // tên để camera tham chiếu (trường 'model' của camera)
        std::string type;               // loại model, vd "yolov5" (factory trong detect/ kiểm tra)
        std::string path;               // file .rknn
        std::string labels;             // file nhãn, mỗi dòng 1 lớp (rỗng = in số lớp)
        float conf = 0.25f;             // ngưỡng điểm 0..1
        float nms  = 0.45f;             // ngưỡng NMS (IoU) 0..1
        std::vector<std::string> classes;   // chỉ giữ các lớp này (tên trong file nhãn), rỗng = tất cả
    };

    // Lưu sự kiện (mục 'events' trong cameras.yaml)
    struct EventsConfig {
        std::string dir;                // thư mục lưu, rỗng = events/ của chương trình (ổ hiện tại)
        int keepDays = 30;              // xoá ngày cũ hơn
        int maxMb = 2048;               // vượt thì xoá ngày cũ nhất
    };

    // Toàn bộ cấu hình: cameras.yaml + models/models.yaml
    struct AppConfig {
        std::vector<ModelConfig> models;    // đọc từ models.yaml, có thể rỗng
        std::vector<CameraConfig> cameras;
        std::string streamServer = "rtsp://127.0.0.1:8554";   // RTSP server nhận luồng phát (mediamtx)
        int npuMhz = 0;                 // xung nhịp NPU cố định (MHz), 0 = tự động (driver tự chỉnh)
        EventsConfig events;
    };

    // path: file camera (cameras.yaml). modelsPath: file danh sách model (models/models.yaml),
    // chưa có file này = chưa có model nào. Đường dẫn tương đối trong models.yaml
    // tính theo thư mục chứa nó; khi đọc vào đổi thành đường dẫn đầy đủ.
    AppConfig loadAppConfig(const std::string& path, const std::string& modelsPath);

    // Ghi ra file YAML (dùng khi sửa qua web). Chú thích '#' trong file cũ không giữ lại.
    void saveAppConfig(const std::string& path, const AppConfig& app);   // chỉ ghi camera
    // File nằm trong thư mục của modelsPath thì ghi tên file (tương đối), chép cả thư mục đi vẫn chạy
    void saveModels(const std::string& modelsPath, const std::vector<ModelConfig>& models);

    // Đọc vùng từ chuỗi YAML / JSON (web gửi JSON {"zones_only": bool, "zones": [...]}),
    // kiểm tra như khi đọc file. Ném std::runtime_error kèm lý do nếu sai.
    std::vector<ZoneConfig> parseZones(const std::string& text, bool* zonesOnly);

}   // namespace camera 