#include "camera/camera_config.hpp"

#include <yaml-cpp/yaml.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <set>
#include <stdexcept>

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

// ---------- Đọc danh sách vùng cảnh báo ----------
std::vector<ZoneConfig> parseZoneList(const YAML::Node& list) {
    if (!list.IsSequence()) fail(list, "'zones' phải là danh sách (mỗi vùng bắt đầu bằng -)");
    if (list.size() > 16) fail(list, "tối đa 16 vùng mỗi camera");
    std::vector<ZoneConfig> zones;
    std::set<std::string> names;
    for (const YAML::Node& n : list) {
        if (!n.IsMap()) fail(n, "mỗi vùng phải là một khối key: value");
        ZoneConfig z;
        z.name = need<std::string>(n, "name");
        if (z.name.empty() || z.name.size() > 32) fail(n["name"], "tên vùng phải có 1..32 ký tự");
        if (!names.insert(z.name).second) fail(n["name"], "trùng tên vùng '" + z.name + "'");
        z.enabled = opt<bool>(n, "enabled", true);
        z.rule = oneOf(n, "rule", "foot", {"foot", "center", "touch"});
        z.classes = opt<std::vector<std::string>>(n, "classes", {});
        const YAML::Node pts = n["points"];
        if (!pts || !pts.IsSequence()) fail(n, "vùng '" + z.name + "': thiếu 'points' (danh sách [x, y])");
        if (pts.size() < 3 || pts.size() > 32) fail(pts, "vùng '" + z.name + "': cần 3..32 điểm");
        for (const YAML::Node& p : pts) {
            float x = 0, y = 0;
            try {
                if (!p.IsSequence() || p.size() != 2) throw YAML::BadConversion(p.Mark());
                x = p[0].as<float>();
                y = p[1].as<float>();
            } catch (const YAML::BadConversion&) {
                fail(p, "vùng '" + z.name + "': mỗi điểm là [x, y]");
            }
            if (!(x >= 0 && x <= 1 && y >= 0 && y <= 1)) fail(p, "vùng '" + z.name + "': tọa độ phải trong 0..1");
            z.points.emplace_back(x, y);
        }
        zones.push_back(std::move(z));
    }
    return zones;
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
            c.passwordEnv = env;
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
    c.model = opt<std::string>(n, "model", "");   // kiểm tra tên có tồn tại ở loadAppConfig

    // Mục 'stream' (không bắt buộc): có là bật phát lại
    if (const YAML::Node s = n["stream"]) {
        if (!s.IsMap()) fail(s, "'stream' phải là một khối key: value");
        StreamConfig& st = c.stream;
        st.enabled     = true;
        st.width       = optRange(s, "width", 1280, 160, 3840);
        st.height      = optRange(s, "height", 720, 120, 2160);
        st.fps         = optRange(s, "fps", 15, 1, 60);
        st.bitrateKbps = optRange(s, "bitrate_kbps", 2000, 100, 20000);
        if (st.width % 2 || st.height % 2) fail(s, "'stream' width/height phải là số chẵn");
    }
    if (const YAML::Node z = n["zones"]) c.zones = parseZoneList(z);
    c.zonesOnly = opt<bool>(n, "zones_only", false);
    return c;
}

// Số thực trong khoảng (ngưỡng conf / nms)
float optRangeF(const YAML::Node& n, const char* key, float def, float lo, float hi) {
    float v = opt<float>(n, key, def);
    if (v < lo || v > hi) {
        char msg[128];   // %g: in 1.5 thay vì 1.500000
        std::snprintf(msg, sizeof(msg), "' = %g, phải trong khoảng %g..%g", v, lo, hi);
        fail(n[key] ? n[key] : n, std::string("'") + key + msg);
    }
    return v;
}

// ---------- Đọc một model ----------
// Không kiểm tra 'type' ở đây: danh sách loại model nằm ở factory của detect/,
// thêm model mới không phải sửa file này.
ModelConfig parseModel(const YAML::Node& n) {
    if (!n.IsMap()) fail(n, "mỗi model phải là một khối key: value");
    ModelConfig m;
    m.name   = need<std::string>(n, "name");
    m.type   = need<std::string>(n, "type");
    m.path   = need<std::string>(n, "path");
    m.labels = opt<std::string>(n, "labels", "");
    m.conf   = optRangeF(n, "conf", 0.25f, 0.0f, 1.0f);
    m.nms    = optRangeF(n, "nms", 0.45f, 0.0f, 1.0f);
    m.classes = opt<std::vector<std::string>>(n, "classes", {});
    if (!m.classes.empty() && m.labels.empty())
        fail(n["classes"], "'classes' cần có 'labels' (lọc theo tên lớp trong file nhãn)");
    return m;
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

namespace {

YAML::Node loadYaml(const std::string& path) {
    try {
        return YAML::LoadFile(path);
    } catch (const YAML::BadFile&) {
        throw std::runtime_error("không mở được file: " + path);
    } catch (const YAML::ParserException& e) {   // sai cú pháp YAML (thụt lề, dấu :)
        throw std::runtime_error(path + ": lỗi cú pháp YAML, dòng " +
                                 std::to_string(e.mark.line + 1) + ": " + e.msg);
    }
}

// Đường dẫn tương đối trong models.yaml → tính từ thư mục chứa models.yaml
std::string resolve(const std::filesystem::path& dir, const std::string& p) {
    if (p.empty() || std::filesystem::path(p).is_absolute()) return p;
    return (dir / p).lexically_normal().string();
}

}  // namespace

AppConfig loadAppConfig(const std::string& path, const std::string& modelsPath) {
    const YAML::Node root = loadYaml(path);
    if (const YAML::Node old = root["models"])
        throw std::runtime_error(path + ", dòng " + std::to_string(old.Mark().line + 1) +
                                 ": mục 'models' đã chuyển sang file " + modelsPath);

    AppConfig app;
    app.streamServer = opt<std::string>(root, "stream_server", app.streamServer);
    if (app.streamServer.rfind("rtsp://", 0) != 0)
        throw std::runtime_error(path + ", dòng " + std::to_string(root["stream_server"].Mark().line + 1) +
                                 ": 'stream_server' phải bắt đầu bằng rtsp://");
    while (!app.streamServer.empty() && app.streamServer.back() == '/') app.streamServer.pop_back();
    app.npuMhz = optRange(root, "npu_mhz", 0, 0, 5000);   // mức có hỗ trợ không: kiểm tra lúc đặt (app/npu_freq)
    if (const YAML::Node e = root["events"]) {   // không bắt buộc
        if (!e.IsMap()) fail(e, "'events' phải là một khối key: value");
        app.events.dir      = opt<std::string>(e, "dir", "");
        app.events.keepDays = optRange(e, "keep_days", 30, 1, 3650);
        app.events.maxMb    = optRange(e, "max_mb", 2048, 10, 10000000);
    }

    // ---------- File models.yaml (chưa có file = chưa có model) ----------
    std::set<std::string> modelNames;
    if (std::filesystem::exists(modelsPath)) {
        const YAML::Node mroot = loadYaml(modelsPath);
        const YAML::Node ml = mroot["models"];
        if (ml && !ml.IsSequence())
            throw std::runtime_error(modelsPath + ", dòng " + std::to_string(ml.Mark().line + 1) +
                                     ": 'models' phải là danh sách (mỗi model bắt đầu bằng -)");
        const std::filesystem::path dir = std::filesystem::path(modelsPath).parent_path();
        for (std::size_t i = 0; ml && i < ml.size(); ++i) {
            ModelConfig m;
            try {
                m = parseModel(ml[i]);
            } catch (const std::runtime_error& e) {
                throw std::runtime_error(modelsPath + ", model #" + std::to_string(i + 1) + ", " + e.what());
            }
            if (!modelNames.insert(m.name).second)
                throw std::runtime_error(modelsPath + ": trùng tên model '" + m.name + "'");
            m.path = resolve(dir, m.path);
            m.labels = resolve(dir, m.labels);
            app.models.push_back(std::move(m));
        }
    }

    // ---------- Mục 'cameras' (bắt buộc) ----------
    const YAML::Node list = root["cameras"];
    if (!list)              throw std::runtime_error(path + ": thiếu mục 'cameras'");
    if (!list.IsSequence()) throw std::runtime_error(path + ", dòng " + std::to_string(list.Mark().line + 1) +
                                                     ": 'cameras' phải là danh sách (mỗi camera bắt đầu bằng -)");
    if (list.size() == 0)   throw std::runtime_error(path + ": 'cameras' đang trống");

    std::set<std::string> names, devices;

    for (std::size_t i = 0; i < list.size(); ++i) {
        CameraConfig c;
        try {
            c = parseCamera(list[i]);
            // camera chọn model phải có trong models.yaml
            if (!c.model.empty() && !modelNames.count(c.model))
                fail(list[i]["model"], "model '" + c.model + "' chưa có trong " + modelsPath);
        } catch (const std::runtime_error& e) {
            // thêm tên file + số thứ tự camera cho dễ tìm
            throw std::runtime_error(path + ", camera #" + std::to_string(i + 1) + ", " + e.what());
        }

        // ---------- Điều kiện 6: không trùng ----------
        if (!names.insert(c.name).second)
            throw std::runtime_error(path + ": trùng tên camera '" + c.name + "'");
        if (c.type == SourceType::Usb && !devices.insert(c.device).second)
            throw std::runtime_error(path + ": hai camera cùng dùng " + c.device);

        app.cameras.push_back(std::move(c));
    }
    return app;
}

namespace {

void writeText(const std::string& path, const char* text) {
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) throw std::runtime_error("không ghi được file: " + path);
    const bool ok = std::fputs(text, f) >= 0 && std::fputs("\n", f) >= 0;
    if (std::fclose(f) != 0 || !ok) throw std::runtime_error("ghi file lỗi: " + path);
}

}  // namespace

// Ghi đúng các trường loadAppConfig() đọc, để đọc lại cho ra cùng cấu hình
void saveAppConfig(const std::string& path, const AppConfig& app) {
    YAML::Emitter out;
    out.SetFloatPrecision(4);   // 0.45f → "0.45" thay vì "0.449999988"
    out << YAML::BeginMap;
    out << YAML::Key << "stream_server" << YAML::Value << app.streamServer;
    if (app.npuMhz) out << YAML::Key << "npu_mhz" << YAML::Value << app.npuMhz;
    out << YAML::Key << "events" << YAML::Value << YAML::BeginMap;
    if (!app.events.dir.empty()) out << YAML::Key << "dir" << YAML::Value << app.events.dir;
    out << YAML::Key << "keep_days" << YAML::Value << app.events.keepDays;
    out << YAML::Key << "max_mb" << YAML::Value << app.events.maxMb;
    out << YAML::EndMap;

    out << YAML::Key << "cameras" << YAML::Value << YAML::BeginSeq;
    for (const auto& c : app.cameras) {
        out << YAML::BeginMap;
        out << YAML::Key << "name" << YAML::Value << c.name;
        if (c.type == SourceType::Rtsp) {
            out << YAML::Key << "url" << YAML::Value << c.url;
            if (!c.username.empty()) out << YAML::Key << "username" << YAML::Value << c.username;
            if (!c.passwordEnv.empty())
                out << YAML::Key << "password_env" << YAML::Value << c.passwordEnv;
            else if (!c.password.empty())
                out << YAML::Key << "password" << YAML::Value << YAML::DoubleQuoted << c.password;
            out << YAML::Key << "codec" << YAML::Value << c.codec;
            out << YAML::Key << "latency_ms" << YAML::Value << c.latencyMs;
        } else {
            out << YAML::Key << "type" << YAML::Value << "usb";
            out << YAML::Key << "device" << YAML::Value << c.device;
            out << YAML::Key << "format" << YAML::Value << c.format;
            out << YAML::Key << "width" << YAML::Value << c.width;
            out << YAML::Key << "height" << YAML::Value << c.height;
            out << YAML::Key << "fps" << YAML::Value << c.fps;
        }
        if (!c.model.empty()) out << YAML::Key << "model" << YAML::Value << c.model;
        if (c.stream.enabled) {
            out << YAML::Key << "stream" << YAML::Value << YAML::BeginMap;
            out << YAML::Key << "width" << YAML::Value << c.stream.width;
            out << YAML::Key << "height" << YAML::Value << c.stream.height;
            out << YAML::Key << "fps" << YAML::Value << c.stream.fps;
            out << YAML::Key << "bitrate_kbps" << YAML::Value << c.stream.bitrateKbps;
            out << YAML::EndMap;
        }
        if (!c.zones.empty()) {
            out << YAML::Key << "zones" << YAML::Value << YAML::BeginSeq;
            for (const auto& z : c.zones) {
                out << YAML::BeginMap;
                out << YAML::Key << "name" << YAML::Value << z.name;
                if (!z.enabled) out << YAML::Key << "enabled" << YAML::Value << false;
                if (z.rule != "foot") out << YAML::Key << "rule" << YAML::Value << z.rule;
                if (!z.classes.empty()) out << YAML::Key << "classes" << YAML::Value << YAML::Flow << z.classes;
                out << YAML::Key << "points" << YAML::Value << YAML::Flow << YAML::BeginSeq;
                for (const auto& p : z.points)
                    out << YAML::Flow << YAML::BeginSeq << p.first << p.second << YAML::EndSeq;
                out << YAML::EndSeq;
                out << YAML::EndMap;
            }
            out << YAML::EndSeq;
        }
        if (c.zonesOnly) out << YAML::Key << "zones_only" << YAML::Value << true;
        out << YAML::Key << "enabled" << YAML::Value << c.enabled;
        out << YAML::EndMap;
    }
    out << YAML::EndSeq;
    out << YAML::EndMap;
    writeText(path, out.c_str());
}

void saveModels(const std::string& modelsPath, const std::vector<ModelConfig>& models) {
    const std::filesystem::path dir = std::filesystem::path(modelsPath).parent_path().lexically_normal();
    auto rel = [&](const std::string& p) {   // file nằm ngay trong thư mục models → chỉ ghi tên file
        const std::filesystem::path f = std::filesystem::path(p).lexically_normal();
        return f.parent_path() == dir ? f.filename().string() : p;
    };
    YAML::Emitter out;
    out.SetFloatPrecision(4);   // 0.45f → "0.45" thay vì "0.449999988"
    out << YAML::BeginMap << YAML::Key << "models" << YAML::Value << YAML::BeginSeq;
    for (const auto& m : models) {
        out << YAML::BeginMap;
        out << YAML::Key << "name" << YAML::Value << m.name;
        out << YAML::Key << "type" << YAML::Value << m.type;
        out << YAML::Key << "path" << YAML::Value << rel(m.path);
        if (!m.labels.empty()) out << YAML::Key << "labels" << YAML::Value << rel(m.labels);
        out << YAML::Key << "conf" << YAML::Value << m.conf;
        out << YAML::Key << "nms" << YAML::Value << m.nms;
        if (!m.classes.empty()) out << YAML::Key << "classes" << YAML::Value << YAML::Flow << m.classes;
        out << YAML::EndMap;
    }
    out << YAML::EndSeq << YAML::EndMap;
    writeText(modelsPath, out.c_str());
}

std::vector<ZoneConfig> parseZones(const std::string& text, bool* zonesOnly) {
    YAML::Node root;
    try {
        root = YAML::Load(text);
    } catch (const YAML::ParserException& e) {
        throw std::runtime_error("dữ liệu vùng sai cú pháp: " + e.msg);
    }
    *zonesOnly = false;
    if (!root || root.IsNull()) return {};
    if (!root.IsMap()) fail(root, "dữ liệu vùng phải là {\"zones_only\": ..., \"zones\": [...]}");
    *zonesOnly = opt<bool>(root, "zones_only", false);
    const YAML::Node list = root["zones"];
    return list && !list.IsNull() ? parseZoneList(list) : std::vector<ZoneConfig>{};
}

}  // namespace camera
