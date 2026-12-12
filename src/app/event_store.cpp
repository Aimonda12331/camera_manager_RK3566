// =============================================================================
// event_store.cpp - Ghi sự kiện theo ngày, dọn file cũ, liệt kê ổ để chọn
// =============================================================================

#include "app/event_store.hpp"

#include <sys/statvfs.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "app/json_util.hpp"
#include "camera/log.hpp"

namespace app {

namespace fs = std::filesystem;

namespace {

constexpr uint64_t kMB = 1024 * 1024;

// "YYYY-MM-DD" và "HH:MM:SS" theo giờ máy, lùi 'daysAgo' ngày
void stamp(std::string* date, std::string* time, int daysAgo = 0) {
    const std::time_t t = std::time(nullptr) - static_cast<std::time_t>(daysAgo) * 86400;
    std::tm lt {};
    localtime_r(&t, &lt);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &lt);
    *date = buf;
    if (time) {
        std::strftime(buf, sizeof(buf), "%H:%M:%S", &lt);
        *time = buf;
    }
}

bool validDate(const std::string& s) {   // đúng dạng YYYY-MM-DD (chặn đường dẫn lạ)
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    for (size_t i = 0; i < s.size(); ++i)
        if (i != 4 && i != 7 && (s[i] < '0' || s[i] > '9')) return false;
    return true;
}

// Các file YYYY-MM-DD.jsonl trong thư mục: ngày → kích thước, cũ nhất trước
std::map<std::string, uint64_t> dayFiles(const std::string& dir) {
    std::map<std::string, uint64_t> m;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        const std::string name = e.path().filename().string();
        if (name.size() == 16 && name.compare(10, 6, ".jsonl") == 0 && validDate(name.substr(0, 10)))
            m[name.substr(0, 10)] = e.file_size(ec);
    }
    return m;
}

}  // namespace

// ================= Danh sách ổ =================

std::vector<StorageMount> storageMounts(const std::string& defaultDir) {
    std::vector<StorageMount> out;
    std::ifstream f("/proc/mounts");
    std::string dev, mount, type, opts, line;
    std::map<std::string, StorageMount> byDev;   // một ổ gắn nhiều chỗ: lấy chỗ ngắn nhất
    while (std::getline(f, line)) {
        std::istringstream in(line);
        if (!(in >> dev >> mount >> type >> opts)) continue;
        const bool disk = dev.rfind("/dev/sd", 0) == 0 || dev.rfind("/dev/nvme", 0) == 0 ||
                          dev.rfind("/dev/mmcblk", 0) == 0;
        if (!disk || mount.rfind("/boot", 0) == 0 || opts.rfind("ro,", 0) == 0) continue;
        auto it = byDev.find(dev);
        if (it != byDev.end() && it->second.mount.size() <= mount.size()) continue;
        StorageMount m;
        m.dev = dev;
        m.mount = mount;
        m.kind = dev.rfind("/dev/nvme", 0) == 0 ? "NVMe"
               : dev.rfind("/dev/sd", 0) == 0   ? "USB / SATA"
                                                : "bộ nhớ trong / thẻ nhớ";
        struct statvfs st {};
        if (::statvfs(mount.c_str(), &st) == 0) {
            m.totalGb = static_cast<double>(st.f_blocks) * st.f_frsize / 1073741824.0;
            m.freeGb = static_cast<double>(st.f_bavail) * st.f_frsize / 1073741824.0;
        }
        byDev[dev] = m;
    }
    // Ổ chứa thư mục mặc định thì lưu vào đó, ổ khác lưu vào <ổ>/cam-manager-events
    std::string home;   // điểm gắn dài nhất là tiền tố của defaultDir
    for (const auto& kv : byDev) {
        const std::string& mp = kv.second.mount;
        const bool prefix = mp == "/" || defaultDir.rfind(mp + "/", 0) == 0;
        if (prefix && mp.size() > home.size()) home = mp;
    }
    for (auto& kv : byDev) {
        StorageMount& m = kv.second;
        m.dir = m.mount == home ? defaultDir : (m.mount == "/" ? "" : m.mount) + "/cam-manager-events";
        out.push_back(m);
    }
    return out;
}

// ================= EventStore =================

EventStore::EventStore(std::string defaultDir, const camera::EventsConfig& cfg)
    : defaultDir_(std::move(defaultDir)), cfg_(cfg), thread_([this] { run(); }) {}

EventStore::~EventStore() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void EventStore::configure(const camera::EventsConfig& c) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_ = c;
        cleanNow_ = true;
    }
    cv_.notify_all();
}

std::string EventStore::dirLocked() const { return cfg_.dir.empty() ? defaultDir_ : cfg_.dir; }

void EventStore::push(Item it) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (queue_.size() >= 1000) {   // luồng ghi kẹt (ổ treo): bỏ bớt, không ăn hết RAM
            dropped_++;
            return;
        }
        queue_.push_back(std::move(it));
    }
    cv_.notify_all();
}

void EventStore::detection(const std::string& cam, const std::string& label, float score) {
    Item it;
    std::string time;
    stamp(&it.date, &time);
    it.line = "{\"t\":" + jsonStr(time) + ",\"cam\":" + jsonStr(cam) + ",\"type\":\"hit\",\"label\":" +
              jsonStr(label) + ",\"score\":" + std::to_string(static_cast<int>(std::lround(score * 100))) + "}";
    push(std::move(it));
}

void EventStore::zone(const std::string& cam, const std::string& zone, const std::string& label, float score) {
    Item it;
    std::string time;
    stamp(&it.date, &time);
    it.line = "{\"t\":" + jsonStr(time) + ",\"cam\":" + jsonStr(cam) + ",\"type\":\"zone\",\"zone\":" +
              jsonStr(zone) + ",\"label\":" + jsonStr(label) +
              ",\"score\":" + std::to_string(static_cast<int>(std::lround(score * 100))) + "}";
    push(std::move(it));
}

void EventStore::error(const std::string& msg) {
    std::string cam, text = msg;   // "[cam_1] mất kết nối" → cam_1 / mất kết nối
    const size_t e = msg.find(']');
    if (!msg.empty() && msg[0] == '[' && e != std::string::npos) {
        cam = msg.substr(1, e - 1);
        const size_t p = msg.find_first_not_of(' ', e + 1);
        text = p == std::string::npos ? "" : msg.substr(p);
    }
    Item it;
    std::string time;
    stamp(&it.date, &time);
    it.line = "{\"t\":" + jsonStr(time) + ",\"cam\":" + jsonStr(cam) + ",\"type\":\"error\",\"text\":" +
              jsonStr(text) + "}";
    push(std::move(it));
}

// Luồng ghi: gom hàng đợi → ghi file theo ngày; mỗi giờ (hoặc khi đổi cấu hình) dọn file cũ
void EventStore::run() {
    auto nextClean = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(mu_);
    for (;;) {
        cv_.wait_until(lk, nextClean, [&] { return stop_ || cleanNow_ || !queue_.empty(); });
        std::deque<Item> batch;
        batch.swap(queue_);
        const std::string dir = dirLocked();
        const camera::EventsConfig cfg = cfg_;
        const bool clean = cleanNow_ || std::chrono::steady_clock::now() >= nextClean;
        const bool stopping = stop_;
        cleanNow_ = false;
        lk.unlock();

        // 1. Thư mục có sẵn không (thư mục trên ổ khác không tự tạo: ổ rút ra thì thôi ghi)
        std::string err;
        std::error_code ec;
        if (dir == defaultDir_) fs::create_directories(dir, ec);
        if (!fs::is_directory(dir, ec))
            err = "không thấy thư mục lưu sự kiện " + dir + " (ổ chưa gắn?) → tạm ngừng ghi";

        // 2. Dọn: bỏ ngày quá hạn, rồi bỏ ngày cũ nhất tới khi dưới giới hạn (giữ hôm nay)
        if (err.empty() && clean) {
            std::string today, cutoff;
            stamp(&today, nullptr);
            stamp(&cutoff, nullptr, cfg.keepDays);
            auto files = dayFiles(dir);
            used_ = 0;
            for (const auto& kv : files) used_ += kv.second;
            for (auto it = files.begin(); it != files.end() && it->first != today;) {
                if (it->first >= cutoff && used_ <= cfg.maxMb * kMB) break;
                fs::remove(dir + "/" + it->first + ".jsonl", ec);
                used_ -= it->second;
                it = files.erase(it);
            }
        }

        // 3. Ghi
        uint64_t lost = 0;
        if (err.empty() && !batch.empty()) {
            std::map<std::string, std::string> byDay;
            for (const auto& it : batch) byDay[it.date] += it.line + "\n";
            for (const auto& kv : byDay) {
                if (used_ + kv.second.size() > cfg.maxMb * kMB) {
                    err = "đã đầy giới hạn " + std::to_string(cfg.maxMb) + " MB (chỉ còn dữ liệu hôm nay) → tạm ngừng ghi";
                    lost += std::count(kv.second.begin(), kv.second.end(), '\n');
                    continue;
                }
                const std::string file = dir + "/" + kv.first + ".jsonl";
                std::ofstream f(file, std::ios::app);
                f << kv.second;
                f.flush();
                if (!f) {
                    err = "ghi " + file + " lỗi: " + std::strerror(errno);
                    lost += std::count(kv.second.begin(), kv.second.end(), '\n');
                    continue;
                }
                used_ += kv.second.size();
            }
        } else if (!err.empty()) {
            lost = batch.size();
        }

        lk.lock();
        dropped_ += lost;
        if (err != error_) {
            error_ = err;
            // Chỉ báo khi lỗi đổi (dòng lỗi này cũng đi vào error() → không lặp vô tận)
            lk.unlock();
            camera::logLine("[sự kiện] " + (err.empty() ? std::string("ghi lại bình thường") : err), !err.empty());
            lk.lock();
        }
        if (clean) nextClean = std::chrono::steady_clock::now() + std::chrono::hours(1);
        if (stopping && queue_.empty()) return;
    }
}

std::string EventStore::statusJson() const {
    std::string dir, err;
    camera::EventsConfig cfg;
    uint64_t dropped;
    {
        std::lock_guard<std::mutex> lk(mu_);
        dir = dirLocked();
        cfg = cfg_;
        err = error_;
        dropped = dropped_;
    }
    uint64_t used = 0;
    for (const auto& kv : dayFiles(dir)) used += kv.second;
    char mb[32];
    std::snprintf(mb, sizeof(mb), "%.2f", static_cast<double>(used) / kMB);
    return "{\"dir\":" + jsonStr(dir) + ",\"isDefault\":" + jsonBool(cfg.dir.empty()) +
           ",\"keepDays\":" + std::to_string(cfg.keepDays) + ",\"maxMb\":" + std::to_string(cfg.maxMb) +
           ",\"usedMb\":" + mb + ",\"error\":" + jsonStr(err) + ",\"dropped\":" + std::to_string(dropped) + "}";
}

std::string EventStore::daysJson() const {
    std::string dir;
    {
        std::lock_guard<std::mutex> lk(mu_);
        dir = dirLocked();
    }
    const auto files = dayFiles(dir);
    std::string j = "[";
    for (auto it = files.rbegin(); it != files.rend(); ++it)
        j += (j.size() > 1 ? "," : "") + jsonStr(it->first);
    return j + "]";
}

std::string EventStore::dayJson(const std::string& date) const {
    if (!validDate(date)) return "[]";
    std::string dir;
    {
        std::lock_guard<std::mutex> lk(mu_);
        dir = dirLocked();
    }
    std::ifstream f(dir + "/" + date + ".jsonl");
    std::string j = "[", line;
    while (std::getline(f, line))
        if (!line.empty() && line.front() == '{' && line.back() == '}') j += (j.size() > 1 ? "," : "") + line;
    return j + "]";
}

}  // namespace app
