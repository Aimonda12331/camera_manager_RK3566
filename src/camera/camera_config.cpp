#include "camera/camera_config.hpp"

#include <yaml-cpp/yaml.h>

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <cctype>

namespace camera {
namespace {   // các hàm trợ giúp, chỉ dùng trong file này

// ---------- Báo lỗi kèm số dòng ----------
// Mark().line bắt đầu từ 0, nên phải +1 cho khớp với số dòng trong editor
[[noreturn]] void fail(const YAML::Node& n, const std::string& msg) {
    throw std::runtime_error("dòng " + std::to_string(n.Mark().line + 1) + ": " + msg);
}

// ---------- Điều kiện 1 + 2: bắt buộc có, đúng kiểu ----------
template <typename T>
T need(const YAML::Node& n, const char* key) {
    const YAML::Node v = n[key];
    if (!v) fail(n, std::string("thiếu trường '") + key + "'");
    try {
        return v.as<T>();
    } catch (const YAML::BadConversion&) {
        fail(v, std::string("'") + key + "' sai kiểu");
    }
}

// Không bắt buộc: thiếu thì dùng giá trị mặc định, có mà sai kiểu thì vẫn báo lỗi
template <typename T>
T opt(const YAML::Node& n, const char* key, const T& def) {
    const YAML::Node v = n[key];
    if (!v) return def;
    try {
        return v.as<T>();
    } catch (const YAML::BadConversion&) {
        fail(v, std::string("'") + key + "' sai kiểu");
    }
}

// ---------- Điều kiện 3: trong khoảng ----------
int optRange(const YAML::Node& n, const char* key, int def, int lo, int hi) {
    int v = opt<int>(n, key, def);
    if (v < lo || v > hi)
        fail(n[key] ? n[key] : n, std::string("'") + key + "' = " + std::to_string(v) +
                 ", phải trong khoảng " + std::to_string(lo) + ".." + std::to_string(hi));
    return v;
}

// ---------- Điều kiện 4: trong danh sách cho phép ----------
std::string oneOf(const YAML::Node& n, const char* key, const std::string& def,
                  std::initializer_list<const char*> allowed) {
    std::string v = opt<std::string>(n, key, def);
    std::string list;
    for (const char* a : allowed) {
        if (v == a) return v;
        list += std::string(list.empty() ? "" : ", ") + a;
    }
    fail(n[key] ? n[key] : n, std::string("'") + key + "' = '" + v + "', chỉ nhận: " + list);
}

// ---------- Mã hóa ký tự đặc biệt trong user/password (@ → %40, ...) ----------
std::string urlEncode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
            out += static_cast<char>(c);
        } else {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

// Chèn "user:pass@" vào sau "rtsp://"
std::string withCredentials(const std::string& url, const std::string& user,
                            const std::string& pass) {
    if (user.empty()) return url;
    auto pos = url.find("://");
    if (pos == std::string::npos) return url;
    pos += 3;
    return url.substr(0, pos) + user + ":" + pass + "@" + url.substr(pos);
}

// ---------- Đọc một camera ----------
CameraConfig parseCamera(const YAML::Node& n) {
    if (!n.IsMap()) fail(n, "mỗi camera phải là một khối key: value");

    CameraConfig c;
    c.name    = need<std::string>(n, "name");
    c.enabled = opt<bool>(n, "enabled", true);

    std::string type = oneOf(n, "type", "rtsp", {"rtsp", "usb"});

    // ---------- Điều kiện 5: phụ thuộc trường khác ----------
    if (type == "rtsp") {
        c.type = SourceType::Rtsp;
        c.url  = need<std::string>(n, "url");
        if (c.url.rfind("rtsp://", 0) != 0)
            fail(n["url"], "url phải bắt đầu bằng rtsp://");
        if (c.url.find('@') != std::string::npos)
            fail(n["url"], "không ghi user/pass trong url, dùng trường username/password");

        c.username = opt<std::string>(n, "username", "");

        // Mật khẩu: lấy trực tiếp, hoặc từ biến môi trường (password_env)
        if (n["password_env"]) {
            std::string env = need<std::string>(n, "password_env");
            const char* p = std::getenv(env.c_str());
            if (!p) fail(n["password_env"], "biến môi trường '" + env + "' chưa được đặt");
            c.password = p;
        } else {
            c.password = opt<std::string>(n, "password", "");
        }

        c.codec     = oneOf(n, "codec", "h265", {"h264", "h265"});
        c.latencyMs = optRange(n, "latency_ms", 200, 0, 5000);
    } else {
        c.type   = SourceType::Usb;
        c.device = need<std::string>(n, "device");
        c.format = oneOf(n, "format", "mjpeg", {"mjpeg", "yuyv"});
        c.width  = optRange(n, "width", 1280, 160, 3840);
        c.height = optRange(n, "height", 720, 120, 2160);
        c.fps    = optRange(n, "fps", 30, 1, 60);
    }
    return c;
}

}  // namespace

// ================= Hàm thành viên =================

std::string CameraConfig::fullUrl() const {
    return withCredentials(url, urlEncode(username), urlEncode(password));
}

std::string CameraConfig::maskedUrl() const {   // dùng khi in log, không lộ mật khẩu
    return withCredentials(url, urlEncode(username), "***");
}

// ================= Hàm chính =================

std::vector<CameraConfig> loadCameraConfig(const std::string& path) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(path);
    } catch (const YAML::BadFile&) {
        throw std::runtime_error("không mở được file: " + path);
    } catch (const YAML::ParserException& e) {   // sai cú pháp YAML (thụt lề, dấu :)
        throw std::runtime_error(path + ": lỗi cú pháp YAML, dòng " +
                                 std::to_string(e.mark.line + 1) + ": " + e.msg);
    }

    const YAML::Node list = root["cameras"];
    if (!list)              throw std::runtime_error(path + ": thiếu mục 'cameras'");
    if (!list.IsSequence()) throw std::runtime_error(path + ": 'cameras' phải là danh sách (mỗi camera bắt đầu bằng -)");
    if (list.size() == 0)   throw std::runtime_error(path + ": 'cameras' đang trống");

    std::vector<CameraConfig> out;
    std::set<std::string> names, devices;

    for (std::size_t i = 0; i < list.size(); ++i) {
        CameraConfig c;
        try {
            c = parseCamera(list[i]);
        } catch (const std::runtime_error& e) {
            // thêm tên file + số thứ tự camera cho dễ tìm
            throw std::runtime_error(path + ", camera #" + std::to_string(i + 1) + ", " + e.what());
        }

        // ---------- Điều kiện 6: không trùng ----------
        if (!names.insert(c.name).second)
            throw std::runtime_error(path + ": trùng tên camera '" + c.name + "'");
        if (c.type == SourceType::Usb && !devices.insert(c.device).second)
            throw std::runtime_error(path + ": hai camera cùng dùng " + c.device);

        out.push_back(std::move(c));
    }
    return out;
}

}  // namespace camera