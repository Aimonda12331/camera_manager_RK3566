// =============================================================================
// system_info.cpp - Đọc số đo của máy từ /proc và /sys
// =============================================================================

#include "app/system_info.hpp"

#include <sys/statvfs.h>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include "app/json_util.hpp"

namespace app {

namespace {

std::string readLine(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

long long readNum(const std::string& path, long long def = -1) {
    try {
        return std::stoll(readLine(path));
    } catch (const std::exception&) {
        return def;
    }
}

}  // namespace

std::string systemJson() {
    namespace fs = std::filesystem;
    std::string j = "{";

    // ---------- Nhiệt độ: mỗi thermal_zone, kèm ngưỡng bắt đầu hạ xung (trip 'passive' đầu tiên) ----------
    j += "\"temps\":[";
    bool first = true;
    std::error_code ec;
    for (int i = 0; fs::exists("/sys/class/thermal/thermal_zone" + std::to_string(i), ec); ++i) {
        const std::string z = "/sys/class/thermal/thermal_zone" + std::to_string(i) + "/";
        const long long t = readNum(z + "temp");
        if (t < 0) continue;
        long long trip = -1;
        for (int k = 0; fs::exists(z + "trip_point_" + std::to_string(k) + "_temp", ec); ++k) {
            if (readLine(z + "trip_point_" + std::to_string(k) + "_type") == "passive") {
                trip = readNum(z + "trip_point_" + std::to_string(k) + "_temp");
                break;
            }
        }
        std::string name = readLine(z + "type");
        if (const auto p = name.find("-thermal"); p != std::string::npos) name.erase(p);
        j += std::string(first ? "" : ",") + "{\"name\":" + jsonStr(name) + ",\"c\":" + jsonNum(t / 1000.0) +
             ",\"throttleC\":" + jsonNum(trip / 1000.0) + "}";
        first = false;
    }
    j += "]";

    // ---------- CPU %: chênh lệch dòng 'cpu' của /proc/stat so với lần gọi trước ----------
    {
        static std::mutex mu;
        static unsigned long long lastBusy = 0, lastTotal = 0;
        std::istringstream in(readLine("/proc/stat"));
        std::string tag;
        unsigned long long v[8] = {};
        in >> tag;
        for (auto& x : v) in >> x;
        const unsigned long long idle = v[3] + v[4];   // idle + iowait
        unsigned long long total = 0;
        for (auto x : v) total += x;
        double pct = 0;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (total > lastTotal) pct = 100.0 * ((total - idle) - lastBusy) / (total - lastTotal);
            lastBusy = total - idle;
            lastTotal = total;
        }
        j += ",\"cpu\":{\"percent\":" + jsonNum(pct) +
             ",\"cores\":" + std::to_string(std::thread::hardware_concurrency()) +
             ",\"mhz\":" + std::to_string(readNum("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 0) / 1000) +
             ",\"maxMhz\":" + std::to_string(readNum("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", 0) / 1000) +
             ",\"load\":" + jsonStr(readLine("/proc/loadavg").substr(0, 14)) + "}";
    }

    // ---------- RAM ----------
    {
        std::ifstream f("/proc/meminfo");
        std::string key;
        long long kb = 0, total = 0, avail = 0;
        std::string unit;
        while (f >> key >> kb >> unit) {
            if (key == "MemTotal:") total = kb;
            if (key == "MemAvailable:") avail = kb;
        }
        j += ",\"mem\":{\"totalMb\":" + std::to_string(total / 1024) + ",\"usedMb\":" + std::to_string((total - avail) / 1024) + "}";
    }

    // ---------- Thẻ nhớ (phân vùng gốc) ----------
    {
        struct statvfs st {};
        double totalGb = 0, freeGb = 0;
        if (::statvfs("/", &st) == 0) {
            totalGb = static_cast<double>(st.f_blocks) * st.f_frsize / 1073741824.0;   // GiB, khớp với df -h
            freeGb = static_cast<double>(st.f_bavail) * st.f_frsize / 1073741824.0;   // GiB, khớp với df -h
        }
        j += ",\"disk\":{\"totalGb\":" + jsonNum(totalGb) + ",\"freeGb\":" + jsonNum(freeGb) + "}";
    }

    // ---------- Tần số NPU / bộ mã hoá / giải mã / GPU (devfreq) ----------
    j += ",\"freq\":[";
    first = true;
    for (const auto& d : fs::directory_iterator("/sys/class/devfreq", ec)) {
        std::string name = d.path().filename().string();   // vd fde40000.npu → npu
        if (const auto p = name.find('.'); p != std::string::npos) name.erase(0, p + 1);
        const long long hz = readNum(d.path().string() + "/cur_freq");
        const long long maxHz = readNum(d.path().string() + "/max_freq");
        if (hz < 0) continue;
        j += std::string(first ? "" : ",") + "{\"name\":" + jsonStr(name) + ",\"mhz\":" + std::to_string(hz / 1000000) +
             ",\"maxMhz\":" + std::to_string(maxHz / 1000000) + "}";
        first = false;
    }
    j += "]";

    j += ",\"uptimeS\":" + std::to_string(readNum("/proc/uptime", 0));   // stoll dừng ở dấu '.'
    return j + "}";
}

}  // namespace app
