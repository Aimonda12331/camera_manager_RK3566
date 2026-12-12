// =============================================================================
// camera_manager.cpp - Bật / tắt / sửa camera và model lúc đang chạy
// =============================================================================

#include "app/camera_manager.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>

#include "app/json_util.hpp"
#include "app/npu_freq.hpp"
#include "camera/log.hpp"

namespace app {

namespace {

// Tên camera / model dùng làm đường dẫn RTSP và tên file → chỉ nhận chữ, số, '_' và '-'
bool validName(const std::string& s) {
    if (s.empty() || s.size() > 32) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

const char* kBadName = "tên chỉ gồm chữ không dấu, số, '_' hoặc '-', tối đa 32 ký tự";

void replaceAll(std::string& s, const std::string& from, const std::string& to) {
    for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size()))
        s.replace(p, from.size(), to);
}

}  // namespace

CameraManager::CameraManager(std::string configPath, std::string modelsPath, camera::AppConfig cfg,
                             pipeline::CameraPipeline::Options opt, EventStore& store)
    : path_(std::move(configPath)), modelsPath_(std::move(modelsPath)), cfg_(std::move(cfg)),
      opt_(std::move(opt)), store_(store) {}

CameraManager::~CameraManager() {
    std::lock_guard<std::mutex> lk(mu_);
    running_.clear();   // mỗi CameraPipeline tự dừng các luồng theo đúng thứ tự
}

void CameraManager::startEnabled() {
    std::lock_guard<std::mutex> lk(mu_);
    if (cfg_.npuMhz) {   // 0 = để driver tự chỉnh, không đụng tới
        const std::string err = setNpuMhz(cfg_.npuMhz);
        camera::logLine("[npu] xung nhịp " + std::to_string(cfg_.npuMhz) + " MHz" + (err.empty() ? "" : ": " + err),
                        !err.empty());
    }
    for (const auto& c : cfg_.cameras) {
        if (!c.enabled) continue;
        if (c.type == camera::SourceType::Rtsp && static_cast<int>(running_.size()) >= kMaxRunning) {
            errors_[c.name] = "chỉ chạy tối đa " + std::to_string(kMaxRunning) + " camera";
            camera::logLine("[" + c.name + "] bỏ qua: " + errors_[c.name], true);
            continue;
        }
        startLocked(c);
    }
}

int CameraManager::runningCount() const {
    std::lock_guard<std::mutex> lk(mu_);
    return static_cast<int>(running_.size());
}

void CameraManager::tick() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& kv : running_) kv.second->tick();
}

const camera::CameraConfig* CameraManager::findLocked(const std::string& name) const {
    for (const auto& c : cfg_.cameras)
        if (c.name == name) return &c;
    return nullptr;
}

// Model gốc: nạp lần đầu có camera cần, các camera dùng bản clone()
detect::Detector* CameraManager::modelLocked(const std::string& name) {
    auto it = models_.find(name);
    if (it != models_.end()) return it->second.get();
    for (const auto& m : cfg_.models) {
        if (m.name != name) continue;
        try {
            models_[name] = detect::createDetector(m);
        } catch (const std::exception& e) {
            camera::logLine("[npu] " + std::string(e.what()) + " → các camera dùng model '" + name +
                            "' chạy không nhận diện", true);
            models_[name] = nullptr;
        }
        return models_[name].get();
    }
    return nullptr;
}

void CameraManager::startLocked(const camera::CameraConfig& c) {
    errors_.erase(c.name);
    if (c.type != camera::SourceType::Rtsp) {
        errors_[c.name] = "chưa hỗ trợ camera usb";
        camera::logLine("[" + c.name + "] bỏ qua: chưa hỗ trợ usb");
        return;
    }
    std::unique_ptr<detect::Detector> det;
    if (!c.model.empty()) {
        if (detect::Detector* base = modelLocked(c.model)) {
            try {
                det = base->clone();
            } catch (const std::exception& e) {
                camera::logLine("[" + c.name + "] nhận diện lỗi: " + e.what() + " → chạy không nhận diện", true);
            }
        }
    }
    try {
        running_[c.name] = std::make_unique<pipeline::CameraPipeline>(
            c, std::move(det), c.stream.enabled ? cfg_.streamServer + "/" + c.name : "", opt_);
        camera::logLine("[" + c.name + "] đã bật");
    } catch (const std::exception& e) {
        errors_[c.name] = e.what();
        camera::logLine("[" + c.name + "] " + e.what(), true);
    }
}

void CameraManager::stopLocked(const std::string& name) {
    auto it = running_.find(name);
    if (it == running_.end()) return;
    running_.erase(it);   // hủy = dừng mọi luồng của camera này
    camera::logLine("[" + name + "] đã tắt");
}

// Ghi file tạm (cameras.yaml hoặc models.yaml) → đọc lại cả cấu hình để kiểm tra
// → hợp lệ thì thay file thật (bản cũ → .bak)
std::string CameraManager::commitLocked(const camera::AppConfig& next, bool modelsChanged) {
    const std::string& file = modelsChanged ? modelsPath_ : path_;
    const std::string tmp = file + ".tmp";
    camera::AppConfig loaded;
    try {
        if (modelsChanged) camera::saveModels(tmp, next.models);
        else camera::saveAppConfig(tmp, next);
        struct stat st {};
        if (::stat(file.c_str(), &st) == 0) ::chmod(tmp.c_str(), st.st_mode & 0777);   // giữ quyền file cũ
        loaded = modelsChanged ? camera::loadAppConfig(path_, tmp) : camera::loadAppConfig(tmp, modelsPath_);
    } catch (const std::exception& e) {
        std::remove(tmp.c_str());
        std::string msg = e.what();
        replaceAll(msg, tmp, "cấu hình");
        return msg;
    }
    struct stat st {};
    const bool existed = ::stat(file.c_str(), &st) == 0;   // models.yaml có thể chưa có
    std::remove((file + ".bak").c_str());
    if ((existed && std::rename(file.c_str(), (file + ".bak").c_str()) != 0) ||
        std::rename(tmp.c_str(), file.c_str()) != 0)
        return "không thay được file " + file;
    cfg_ = std::move(loaded);
    return "";
}

std::string CameraManager::saveCamera(const std::string& original, camera::CameraConfig c, bool keepPassword) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!validName(c.name)) return kBadName;

    camera::AppConfig next = cfg_;
    auto& cams = next.cameras;
    auto pos = cams.end();
    if (!original.empty()) {
        pos = std::find_if(cams.begin(), cams.end(), [&](const auto& x) { return x.name == original; });
        if (pos == cams.end()) return "không có camera '" + original + "'";
    }
    if (c.name != original && findLocked(c.name)) return "đã có camera tên '" + c.name + "'";

    if (pos != cams.end()) {   // form camera không gửi vùng → giữ vùng cũ
        c.zones = pos->zones;
        c.zonesOnly = pos->zonesOnly;
    }
    if (pos != cams.end() && keepPassword) {
        c.password = pos->password;
        c.passwordEnv = pos->passwordEnv;
    }
    const bool wasRunning = !original.empty() && running_.count(original);
    if (c.enabled && !wasRunning && static_cast<int>(running_.size()) >= kMaxRunning)
        return "đã đủ " + std::to_string(kMaxRunning) + " camera đang chạy, hãy tắt bớt trước";

    if (pos != cams.end()) *pos = c;
    else cams.push_back(c);

    if (std::string err = commitLocked(next, false); !err.empty()) return err;

    if (wasRunning) stopLocked(original);
    errors_.erase(original);
    if (const auto* saved = findLocked(c.name); saved && saved->enabled) startLocked(*saved);
    camera::logLine("[" + c.name + "] đã lưu cấu hình");
    return "";
}

std::string CameraManager::setEnabled(const std::string& name, bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!findLocked(name)) return "không có camera '" + name + "'";
    if (on && !running_.count(name) && static_cast<int>(running_.size()) >= kMaxRunning)
        return "đã đủ " + std::to_string(kMaxRunning) + " camera đang chạy, hãy tắt bớt trước";

    camera::AppConfig next = cfg_;
    for (auto& c : next.cameras)
        if (c.name == name) c.enabled = on;
    if (std::string err = commitLocked(next, false); !err.empty()) return err;

    if (on) {
        if (!running_.count(name)) startLocked(*findLocked(name));
    } else {
        stopLocked(name);
        errors_.erase(name);
    }
    return "";
}

std::string CameraManager::removeCamera(const std::string& name) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!findLocked(name)) return "không có camera '" + name + "'";
    camera::AppConfig next = cfg_;
    next.cameras.erase(std::remove_if(next.cameras.begin(), next.cameras.end(),
                                      [&](const auto& c) { return c.name == name; }),
                       next.cameras.end());
    if (next.cameras.empty()) return "phải còn ít nhất 1 camera trong cấu hình";
    if (std::string err = commitLocked(next, false); !err.empty()) return err;
    stopLocked(name);
    errors_.erase(name);
    camera::logLine("[" + name + "] đã xoá khỏi cấu hình");
    return "";
}

std::string CameraManager::addModel(const camera::ModelConfig& m) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!validName(m.name)) return kBadName;
    for (const auto& x : cfg_.models)
        if (x.name == m.name) return "đã có model tên '" + m.name + "'";

    // Nạp thử ngay: model hỏng / sai loại thì báo lỗi luôn, không ghi vào cấu hình
    std::unique_ptr<detect::Detector> det;
    try {
        det = detect::createDetector(m);
    } catch (const std::exception& e) {
        return std::string("nạp model lỗi: ") + e.what();
    }
    camera::AppConfig next = cfg_;
    next.models.push_back(m);
    if (std::string err = commitLocked(next, true); !err.empty()) return err;
    models_[m.name] = std::move(det);
    camera::logLine("[npu] đã thêm model " + m.name + " (" + m.type + ")");
    return "";
}

std::string CameraManager::updateModel(camera::ModelConfig m, std::vector<std::string>* oldFiles) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = std::find_if(cfg_.models.begin(), cfg_.models.end(), [&](const auto& x) { return x.name == m.name; });
    if (it == cfg_.models.end()) return "không có model '" + m.name + "'";
    if (m.path.empty()) m.path = it->path;        // không tải file mới = giữ file cũ
    if (m.labels.empty()) m.labels = it->labels;

    std::unique_ptr<detect::Detector> det;   // nạp thử cấu hình mới, lỗi thì giữ nguyên cái cũ
    try {
        det = detect::createDetector(m);
    } catch (const std::exception& e) {
        return std::string("nạp model lỗi: ") + e.what();
    }
    const camera::ModelConfig old = *it;
    camera::AppConfig next = cfg_;
    next.models[it - cfg_.models.begin()] = m;
    if (std::string err = commitLocked(next, true); !err.empty()) return err;

    // Camera đang dùng model này: dừng → thay model gốc → chạy lại (bản clone phải hủy trước model gốc)
    std::vector<std::string> users;
    for (const auto& c : cfg_.cameras)
        if (c.model == m.name && running_.count(c.name)) users.push_back(c.name);
    for (const auto& n : users) stopLocked(n);
    models_[m.name] = std::move(det);
    for (const auto& n : users) startLocked(*findLocked(n));

    if (oldFiles) {
        if (old.path != m.path) oldFiles->push_back(old.path);
        if (!old.labels.empty() && old.labels != m.labels) oldFiles->push_back(old.labels);
    }
    camera::logLine("[npu] đã sửa model " + m.name);
    return "";
}

std::string CameraManager::removeModel(const std::string& name, std::vector<std::string>* oldFiles) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = std::find_if(cfg_.models.begin(), cfg_.models.end(), [&](const auto& m) { return m.name == name; });
    if (it == cfg_.models.end()) return "không có model '" + name + "'";
    for (const auto& c : cfg_.cameras)
        if (c.model == name) return "camera '" + c.name + "' đang dùng model này, đổi model của camera trước";

    const camera::ModelConfig old = *it;
    camera::AppConfig next = cfg_;
    next.models.erase(next.models.begin() + (it - cfg_.models.begin()));
    if (std::string err = commitLocked(next, true); !err.empty()) return err;
    models_.erase(name);
    if (oldFiles) {
        oldFiles->push_back(old.path);
        if (!old.labels.empty()) oldFiles->push_back(old.labels);
    }
    camera::logLine("[npu] đã bỏ model " + name);
    return "";
}

std::string CameraManager::setNpu(int mhz) {
    std::lock_guard<std::mutex> lk(mu_);
    if (std::string err = setNpuMhz(mhz); !err.empty()) return err;
    camera::AppConfig next = cfg_;
    next.npuMhz = mhz;
    if (std::string err = commitLocked(next, false); !err.empty()) {
        setNpuMhz(cfg_.npuMhz);   // không lưu được thì trả NPU về mức cũ
        return err;
    }
    camera::logLine("[npu] xung nhịp: " + (mhz ? std::to_string(mhz) + " MHz" : std::string("tự động")));
    return "";
}

std::string CameraManager::setEvents(camera::EventsConfig e) {
    std::lock_guard<std::mutex> lk(mu_);
    if (e.dir == store_.defaultDir()) e.dir = "";
    if (!e.dir.empty()) {
        bool listed = false;
        for (const auto& m : storageMounts(store_.defaultDir())) listed = listed || m.dir == e.dir;
        if (!listed) return "chỉ chọn được ổ trong danh sách";
        std::error_code ec;
        std::filesystem::create_directory(e.dir, ec);
        if (!std::filesystem::is_directory(e.dir) || ::access(e.dir.c_str(), W_OK) != 0)
            return "không ghi được vào " + e.dir + " (ổ chưa cấp quyền ghi cho user chạy chương trình?)";
    }
    camera::AppConfig next = cfg_;
    next.events = e;
    if (std::string err = commitLocked(next, false); !err.empty()) return err;
    store_.configure(cfg_.events);
    camera::logLine("[sự kiện] lưu ở " + (e.dir.empty() ? store_.defaultDir() : e.dir) + ", giữ " +
                    std::to_string(e.keepDays) + " ngày, tối đa " + std::to_string(e.maxMb) + " MB");
    return "";
}

std::string CameraManager::setZones(const std::string& name, std::vector<camera::ZoneConfig> zones, bool zonesOnly) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!findLocked(name)) return "không có camera '" + name + "'";
    camera::AppConfig next = cfg_;
    for (auto& c : next.cameras)
        if (c.name == name) {
            c.zones = zones;
            c.zonesOnly = zonesOnly;
        }
    if (std::string err = commitLocked(next, false); !err.empty()) return err;
    if (auto r = running_.find(name); r != running_.end()) r->second->setZones(std::move(zones), zonesOnly);
    camera::logLine("[" + name + "] đã lưu vùng cảnh báo");
    return "";
}

std::string CameraManager::stateJson() const {
    std::lock_guard<std::mutex> lk(mu_);
    const std::string dir = std::filesystem::path(modelsPath_).parent_path().string() + "/";
    auto shortPath = [&](const std::string& p) { return p.rfind(dir, 0) == 0 ? p.substr(dir.size()) : p; };
    std::string j = "{\"maxRunning\":" + std::to_string(kMaxRunning) + ",\"types\":[";
    bool first = true;
    for (const auto& t : detect::detectorTypes()) {
        j += (first ? "" : ",") + jsonStr(t);
        first = false;
    }

    j += "],\"npu\":{\"mhz\":" + std::to_string(cfg_.npuMhz) + ",\"freqs\":[";
    first = true;
    for (int f : npuFreqsMhz()) {
        j += (first ? "" : ",") + std::to_string(f);
        first = false;
    }

    j += "]},\"models\":[";
    first = true;
    for (const auto& m : cfg_.models) {
        bool used = false;
        for (const auto& c : cfg_.cameras) used = used || c.model == m.name;
        std::string classes;
        for (const auto& cl : m.classes) classes += (classes.empty() ? "" : ",") + jsonStr(cl);
        j += std::string(first ? "" : ",") + "{\"name\":" + jsonStr(m.name) + ",\"type\":" + jsonStr(m.type) +
             ",\"path\":" + jsonStr(shortPath(m.path)) + ",\"labels\":" + jsonStr(shortPath(m.labels)) +
             ",\"conf\":" + jsonNum(m.conf * 100) + ",\"nms\":" + jsonNum(m.nms * 100) +
             ",\"classes\":[" + classes + "],\"used\":" + jsonBool(used) + "}";
        first = false;
    }

    j += "],\"cameras\":[";
    first = true;
    for (const auto& c : cfg_.cameras) {
        auto r = running_.find(c.name);
        auto e = errors_.find(c.name);
        j += std::string(first ? "" : ",") + "{\"name\":" + jsonStr(c.name) +
             ",\"type\":" + jsonStr(c.type == camera::SourceType::Rtsp ? "rtsp" : "usb") +
             ",\"enabled\":" + jsonBool(c.enabled) + ",\"running\":" + jsonBool(r != running_.end()) +
             ",\"error\":" + jsonStr(e != errors_.end() ? e->second : "") +
             ",\"url\":" + jsonStr(c.type == camera::SourceType::Rtsp ? c.url : c.device) +
             ",\"username\":" + jsonStr(c.username) +
             ",\"hasPassword\":" + jsonBool(!c.password.empty()) +
             ",\"passwordEnv\":" + jsonStr(c.passwordEnv) +
             ",\"codec\":" + jsonStr(c.codec) + ",\"latencyMs\":" + std::to_string(c.latencyMs) +
             ",\"model\":" + jsonStr(c.model) +
             ",\"stream\":{\"enabled\":" + jsonBool(c.stream.enabled) +
             ",\"width\":" + std::to_string(c.stream.width) + ",\"height\":" + std::to_string(c.stream.height) +
             ",\"fps\":" + std::to_string(c.stream.fps) +
             ",\"bitrateKbps\":" + std::to_string(c.stream.bitrateKbps) + "}";
        j += ",\"zones\":[";
        for (size_t zi = 0; zi < c.zones.size(); ++zi) {
            const auto& z = c.zones[zi];
            std::string cls, pts;
            for (const auto& cl : z.classes) cls += (cls.empty() ? "" : ",") + jsonStr(cl);
            for (const auto& p : z.points) {
                char buf[48];
                std::snprintf(buf, sizeof(buf), "[%.4f,%.4f]", p.first, p.second);
                pts += (pts.empty() ? "" : ",") + std::string(buf);
            }
            j += std::string(zi ? "," : "") + "{\"name\":" + jsonStr(z.name) + ",\"enabled\":" + jsonBool(z.enabled) +
                 ",\"rule\":" + jsonStr(z.rule) +
                 ",\"classes\":[" + cls + "],\"points\":[" + pts + "]}";
        }
        j += "],\"zonesOnly\":" + std::string(jsonBool(c.zonesOnly));
        if (r != running_.end()) {
            const auto s = r->second->stats();
            j += ",\"stats\":{\"online\":" + std::string(jsonBool(s.online)) +
                 ",\"dec\":" + std::to_string(s.dec) + ",\"drop\":" + std::to_string(s.drop) +
                 ",\"q\":" + std::to_string(s.qMax) + ",\"kbit\":" + std::to_string(s.kbit) +
                 ",\"reconnects\":" + std::to_string(s.reconnects) + ",\"rgaMs\":" + jsonNum(s.rgaMs) +
                 ",\"hasNpu\":" + jsonBool(s.hasNpu) + ",\"npuFps\":" + std::to_string(s.npuFps) +
                 ",\"npuMs\":" + jsonNum(s.npuMs) + ",\"seen\":" + jsonStr(s.seen) +
                 ",\"hasStream\":" + jsonBool(s.hasStream) + ",\"outFps\":" + std::to_string(s.outFps) +
                 ",\"outMs\":" + jsonNum(s.outMs) + ",\"outKbit\":" + std::to_string(s.outKbit) +
                 ",\"streaming\":" + jsonBool(s.streaming) +
                 ",\"srcW\":" + std::to_string(s.srcW) + ",\"srcH\":" + std::to_string(s.srcH) + ",\"alerts\":[";
            for (size_t ai = 0; ai < s.alerts.size(); ++ai) j += (ai ? "," : "") + jsonStr(s.alerts[ai]);
            j += "]}";
        }
        j += "}";
        first = false;
    }
    return j + "]}";
}

}  // namespace app
