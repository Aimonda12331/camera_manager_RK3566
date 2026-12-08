// =============================================================================
// npu_freq.cpp - Đọc các mức xung NPU và ghi min_freq / max_freq
// =============================================================================

#include "app/npu_freq.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace app {

namespace {

// Thư mục devfreq của NPU (tên kết thúc bằng ".npu", vd fde40000.npu trên RK3566)
std::string npuDir() {
    std::error_code ec;
    for (const auto& d : std::filesystem::directory_iterator("/sys/class/devfreq", ec)) {
        const std::string name = d.path().filename().string();
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".npu") == 0) return d.path().string();
    }
    return "";
}

std::string writeHz(const std::string& file, long long hz) {
    std::ofstream f(file);
    if (f) f << hz;
    if (f) f.flush();
    if (f) return "";
    const int err = errno;
    if (err == EACCES || err == EPERM)
        return "không có quyền ghi " + file + " → chạy ./setup_npu_freq.sh một lần (cài luật udev cho nhóm video)";
    return "ghi " + file + " lỗi: " + std::strerror(err);
}

}  // namespace

std::vector<int> npuFreqsMhz() {
    std::vector<int> v;
    const std::string dir = npuDir();
    if (dir.empty()) return v;
    std::ifstream f(dir + "/available_frequencies");
    long long hz = 0;
    while (f >> hz) v.push_back(static_cast<int>(hz / 1000000));
    std::sort(v.begin(), v.end());
    return v;
}

std::string setNpuMhz(int mhz) {
    const std::string dir = npuDir();
    const std::vector<int> freqs = npuFreqsMhz();
    if (dir.empty() || freqs.empty()) return "máy này không có NPU devfreq";
    if (mhz != 0 && std::find(freqs.begin(), freqs.end(), mhz) == freqs.end())
        return "NPU không hỗ trợ mức " + std::to_string(mhz) + " MHz";

    // Ghi theo thứ tự để lúc nào cũng có min <= max (kernel từ chối nếu ngược)
    const long long lo = freqs.front() * 1000000LL, hi = freqs.back() * 1000000LL;
    const long long target = mhz * 1000000LL;
    std::string err = writeHz(dir + "/min_freq", lo);
    if (err.empty()) err = writeHz(dir + "/max_freq", mhz ? target : hi);
    if (err.empty()) err = writeHz(dir + "/min_freq", mhz ? target : lo);
    return err;
}

}  // namespace app
