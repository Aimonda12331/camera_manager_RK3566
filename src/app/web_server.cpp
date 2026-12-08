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

WebServer::WebServer(CameraManager& mgr, EventLog& log, std::string webDir, std::string modelsDir, int port)
    : mgr_(mgr), log_(log), webDir_(std::move(webDir)), modelsDir_(std::move(modelsDir)),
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

    s.Post("/api/cameras/:name/enable", [this](const httplib::Request& req, httplib::Response& res) {
        reply(res, mgr_.setEnabled(req.path_params.at("name"), true));
    });
    s.Post("/api/cameras/:name/disable", [this](const httplib::Request& req, httplib::Response& res) {
        reply(res, mgr_.setEnabled(req.path_params.at("name"), false));
    });
    s.Delete("/api/cameras/:name", [this](const httplib::Request& req, httplib::Response& res) {
        reply(res, mgr_.removeCamera(req.path_params.at("name")));
    });

    // Tải model: lưu vào models/<tên>.rknn (+ <tên>.txt), nạp thử, lỗi thì xoá file
    s.Post("/api/models", [this](const httplib::Request& req, httplib::Response& res) {
        camera::ModelConfig m;
        try {
            m.name = field(req, "name");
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

        if (!req.has_file("rknn") || req.get_file_value("rknn").content.empty())
            return reply(res, "chưa chọn file .rknn");
        if (m.name.empty() || m.name.find('/') != std::string::npos || m.name.find("..") != std::string::npos)
            return reply(res, "tên model không hợp lệ");

        std::error_code ec;
        std::filesystem::create_directories(modelsDir_, ec);
        m.path = modelsDir_ + "/" + m.name + ".rknn";
        if (std::filesystem::exists(m.path)) return reply(res, "đã có file " + m.path);
        if (!writeFile(m.path, req.get_file_value("rknn").content)) return reply(res, "không ghi được " + m.path);
        if (req.has_file("labels") && !req.get_file_value("labels").content.empty()) {
            m.labels = modelsDir_ + "/" + m.name + ".txt";
            if (!writeFile(m.labels, req.get_file_value("labels").content)) {
                std::remove(m.path.c_str());
                return reply(res, "không ghi được " + m.labels);
            }
        }
        const std::string err = mgr_.addModel(m);
        if (!err.empty()) {
            std::remove(m.path.c_str());
            if (!m.labels.empty()) std::remove(m.labels.c_str());
        }
        reply(res, err);
    });

    s.Delete("/api/models/:name", [this](const httplib::Request& req, httplib::Response& res) {
        const std::string name = req.path_params.at("name");
        std::string path;
        const std::string err = mgr_.removeModel(name, &path);
        // Chỉ xoá file do web tải lên (nằm trong models/), không đụng model ở chỗ khác
        if (err.empty() && path.rfind(modelsDir_ + "/", 0) == 0) {
            std::remove(path.c_str());
            std::remove((modelsDir_ + "/" + name + ".txt").c_str());
        }
        reply(res, err);
    });
}

}  // namespace app
