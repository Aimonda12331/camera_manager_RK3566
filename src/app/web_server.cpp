// =============================================================================
// web_server.cpp - Các đường dẫn API + phục vụ trang web tĩnh
// =============================================================================

#include "app/web_server.hpp"

#include <httplib.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "app/json_util.hpp"
#include "app/system_info.hpp"
#include "camera/log.hpp"

namespace app {

namespace {

// Lấy một trường của form (form-data hoặc x-www-form-urlencoded), không có thì ""
std::string field(const httplib::Request& req, const std::string& key) {
    if (req.has_file(key)) return req.get_file_value(key).content;
    if (req.has_param(key)) return req.get_param_value(key);
    return "";
}

// Số nguyên trong form; sai thì ném lỗi kèm tên trường
int intField(const httplib::Request& req, const std::string& key, int def) {
    const std::string s = field(req, key);
    if (s.empty()) return def;
    try {
        size_t n = 0;
        const int v = std::stoi(s, &n);
        if (n == s.size()) return v;
    } catch (const std::exception&) {
    }
    throw std::invalid_argument("'" + key + "' phải là số nguyên");
}

float floatField(const httplib::Request& req, const std::string& key, float def) {
    const std::string s = field(req, key);
    if (s.empty()) return def;
    try {
        size_t n = 0;
        const float v = std::stof(s, &n);
        if (n == s.size()) return v;
    } catch (const std::exception&) {
    }
    throw std::invalid_argument("'" + key + "' phải là số");
}

// "" → {"ok":true}; có lỗi → 400 {"error":"..."}
void reply(httplib::Response& res, const std::string& err) {
    if (err.empty()) {
        res.set_content("{\"ok\":true}", "application/json");
    } else {
        res.status = 400;
        res.set_content("{\"error\":" + jsonStr(err) + "}", "application/json");
    }
}

bool writeFile(const std::string& path, const std::string& data) {
    std::ofstream f(path, std::ios::binary);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(f);
}

}  // namespace

WebServer::WebServer(CameraManager& mgr, EventLog& log, EventStore& store, std::string webDir,
                     std::string modelsDir, int port)
    : mgr_(mgr), log_(log), store_(store), webDir_(std::move(webDir)), modelsDir_(std::move(modelsDir)),
      svr_(std::make_unique<httplib::Server>()) {
    routes();
    if (!svr_->bind_to_port("0.0.0.0", port))
        throw std::runtime_error("không mở được cổng web " + std::to_string(port));
    thread_ = std::thread([this] { svr_->listen_after_bind(); });
    camera::logLine("[web] giao diện: http://<IP của Pi>:" + std::to_string(port) + "/");
}

WebServer::~WebServer() {
    log_.close();   // trình duyệt đang chờ log được thả ra ngay
    svr_->stop();
    if (thread_.joinable()) thread_.join();
}

void WebServer::routes() {
    httplib::Server& s = *svr_;
    s.set_payload_max_length(200 * 1024 * 1024);   // file .rknn thường vài chục MB
    if (!s.set_mount_point("/", webDir_))
        camera::logLine("[web] không thấy thư mục giao diện " + webDir_, true);

    s.Get("/api/state", [this](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "no-store");
        res.set_content(mgr_.stateJson(), "application/json");
    });

    // Log trực tiếp: gửi các dòng còn giữ, rồi mỗi dòng mới ngay khi có
    s.Get("/api/system", [](const httplib::Request&, httplib::Response& res) {
        res.set_content(systemJson(), "application/json");
    });

    s.Post("/api/npu", [this](const httplib::Request& req, httplib::Response& res) {
        try {
            reply(res, mgr_.setNpu(intField(req, "mhz", 0)));
        } catch (const std::exception& e) {
            reply(res, e.what());
        }
    });

    // ---------- Sự kiện đã lưu ----------
    s.Get("/api/history", [this](const httplib::Request&, httplib::Response& res) {
        res.set_content(store_.daysJson(), "application/json");
    });
    s.Get("/api/history/:date", [this](const httplib::Request& req, httplib::Response& res) {
        res.set_content(store_.dayJson(req.path_params.at("date")), "application/json");
    });
    s.Get("/api/storage", [this](const httplib::Request&, httplib::Response& res) {
        std::string j = "{\"status\":" + store_.statusJson() + ",\"mounts\":[";
        bool first = true;
        for (const auto& m : storageMounts(store_.defaultDir())) {
            j += std::string(first ? "" : ",") + "{\"mount\":" + jsonStr(m.mount) + ",\"dev\":" + jsonStr(m.dev) +
                 ",\"kind\":" + jsonStr(m.kind) + ",\"dir\":" + jsonStr(m.dir) +
                 ",\"totalGb\":" + jsonNum(m.totalGb) + ",\"freeGb\":" + jsonNum(m.freeGb) + "}";
            first = false;
        }
        res.set_content(j + "]}", "application/json");
    });
    s.Post("/api/storage", [this](const httplib::Request& req, httplib::Response& res) {
        camera::EventsConfig e;
        try {
            e.dir = field(req, "dir");
            e.keepDays = intField(req, "keep_days", 30);
            e.maxMb = intField(req, "max_mb", 2048);
        } catch (const std::exception& ex) {
            return reply(res, ex.what());
        }
        reply(res, mgr_.setEvents(e));
    });

    s.Get("/api/events", [this](const httplib::Request& req, httplib::Response& res) {
        uint64_t last = 0;
        if (req.has_header("Last-Event-ID")) last = std::strtoull(req.get_header_value("Last-Event-ID").c_str(), nullptr, 10);
        res.set_header("Cache-Control", "no-store");
        res.set_chunked_content_provider("text/event-stream", [this, last](size_t, httplib::DataSink& sink) mutable {
            const auto events = log_.waitAfter(last, std::chrono::seconds(15));
            if (log_.closed()) return false;
            if (events.empty()) {   // giữ kết nối: dòng chú thích, trình duyệt bỏ qua
                static const std::string ping = ": ping\n\n";
                return sink.write(ping.data(), ping.size());
            }
            for (const auto& e : events) {
                const std::string msg = "id: " + std::to_string(e.id) + "\ndata: {\"time\":" + jsonStr(e.time) +
                                        ",\"text\":" + jsonStr(e.text) + ",\"error\":" + jsonBool(e.error) + "}\n\n";
                if (!sink.write(msg.data(), msg.size())) return false;
                last = e.id;
            }
            return true;
        });
    });

    // Thêm (original rỗng) hoặc sửa camera. Mật khẩu để trống khi sửa = giữ mật khẩu cũ.
    s.Post("/api/cameras", [this](const httplib::Request& req, httplib::Response& res) {
        camera::CameraConfig c;
        try {
            c.name = field(req, "name");
            c.url = field(req, "url");
            c.username = field(req, "username");
            c.password = field(req, "password");
            c.codec = field(req, "codec");
            c.latencyMs = intField(req, "latency_ms", 200);
            c.model = field(req, "model");
            c.enabled = field(req, "enabled") == "1";
            c.stream.enabled = field(req, "stream") == "1";
            c.stream.width = intField(req, "stream_width", 1280);
            c.stream.height = intField(req, "stream_height", 720);
            c.stream.fps = intField(req, "stream_fps", 15);
            c.stream.bitrateKbps = intField(req, "bitrate_kbps", 2000);
        } catch (const std::exception& e) {
            return reply(res, e.what());
        }
        const std::string original = field(req, "original");
        reply(res, mgr_.saveCamera(original, c, !original.empty() && c.password.empty()));
    });

    // Vùng cảnh báo: thân yêu cầu là JSON
    //   {"zones_only": bool, "zones": [{name, enabled, rule, classes, points:[[x,y]...]}, ...]}
    s.Post("/api/cameras/:name/zones", [this](const httplib::Request& req, httplib::Response& res) {
        std::vector<camera::ZoneConfig> zones;
        bool only = false;
        try {
            zones = camera::parseZones(req.body, &only);
        } catch (const std::exception& e) {
            return reply(res, e.what());
        }
        reply(res, mgr_.setZones(req.path_params.at("name"), std::move(zones), only));
    });

    s.Post("/api/cameras/:name/enable", [this](const httplib::Request& req, httplib::Response& res) {
        reply(res, mgr_.setEnabled(req.path_params.at("name"), true));
    });
    s.Post("/api/cameras/:name/disable", [this](const httplib::Request& req, httplib::Response& res) {
        reply(res, mgr_.setEnabled(req.path_params.at("name"), false));
    });
    s.Delete("/api/cameras/:name", [this](const httplib::Request& req, httplib::Response& res) {
        reply(res, mgr_.removeCamera(req.path_params.at("name")));
    });

    // Thêm / sửa model (original = tên model đang sửa). File tải lên lưu vào models/,
    // nạp thử lên NPU; lỗi thì xoá file vừa ghi, thành công thì xoá file cũ không còn dùng.
    s.Post("/api/models", [this](const httplib::Request& req, httplib::Response& res) {
        const std::string original = field(req, "original");
        camera::ModelConfig m;
        try {
            m.name = original.empty() ? field(req, "name") : original;   // sửa: không đổi tên
            m.type = field(req, "type");
            m.conf = floatField(req, "conf", 0.25f);
            m.nms = floatField(req, "nms", 0.45f);
        } catch (const std::exception& e) {
            return reply(res, e.what());
        }
        const std::string classes = field(req, "classes");
        for (size_t a = 0; a < classes.size();) {
            size_t b = classes.find(',', a);
            if (b == std::string::npos) b = classes.size();
            std::string cl = classes.substr(a, b - a);
            cl.erase(0, cl.find_first_not_of(' '));
            cl.erase(cl.find_last_not_of(' ') + 1);
            if (!cl.empty()) m.classes.push_back(cl);
            a = b + 1;
        }

        auto has = [&](const char* key) { return req.has_file(key) && !req.get_file_value(key).content.empty(); };
        if (original.empty() && !has("rknn")) return reply(res, "chưa chọn file .rknn");
        if (m.name.empty() || m.name.find('/') != std::string::npos || m.name.find("..") != std::string::npos)
            return reply(res, "tên model không hợp lệ");

        std::error_code ec;
        std::filesystem::create_directories(modelsDir_, ec);
        std::vector<std::string> written;
        auto store = [&](const char* key, const char* ext, std::string& dst) {
            if (!has(key)) return true;
            dst = freshPath(m.name, ext);
            if (!writeFile(dst, req.get_file_value(key).content)) return false;
            written.push_back(dst);
            return true;
        };
        if (!store("rknn", ".rknn", m.path) || !store("labels", ".txt", m.labels)) {
            removeFiles(written);
            return reply(res, "không ghi được file vào " + modelsDir_);
        }

        std::vector<std::string> old;
        const std::string err = original.empty() ? mgr_.addModel(m) : mgr_.updateModel(m, &old);
        removeFiles(err.empty() ? old : written);
        reply(res, err);
    });

    s.Delete("/api/models/:name", [this](const httplib::Request& req, httplib::Response& res) {
        std::vector<std::string> old;
        const std::string err = mgr_.removeModel(req.path_params.at("name"), &old);
        removeFiles(old);
        reply(res, err);
    });
}

// models/<tên><đuôi>; đã có (vd đang thay file cũ) thì <tên>-1<đuôi>, <tên>-2<đuôi>...
std::string WebServer::freshPath(const std::string& name, const char* ext) const {
    std::string p = modelsDir_ + "/" + name + ext;
    for (int i = 1; std::filesystem::exists(p); ++i) p = modelsDir_ + "/" + name + "-" + std::to_string(i) + ext;
    return p;
}

// Chỉ xoá file nằm trong models/, không đụng file model ở chỗ khác
void WebServer::removeFiles(const std::vector<std::string>& files) const {
    for (const auto& f : files)
        if (f.rfind(modelsDir_ + "/", 0) == 0) std::remove(f.c_str());
}

}  // namespace app
