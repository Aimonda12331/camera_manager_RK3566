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
        std::string format = "mjpeg";   // mjpeg | yuv
        int width = 1280, height = 720, fps = 30;

        std::string fullUrl() const;
        std::string maskedUrl() const;
    };
    std::vector<CameraConfig> loadCameraConfig(const std::string& path);

}   // namespace camera 