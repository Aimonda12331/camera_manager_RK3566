// =============================================================================
// postprocess.cpp - Nhãn, NMS, kẹp khung (dùng chung cho mọi model)
// =============================================================================

#include "detect/postprocess.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace detect {

std::vector<std::string> loadLabels(const std::string& path) {
    std::vector<std::string> out;
    if (path.empty()) return out;
    std::ifstream f(path);
    if (!f) throw std::runtime_error("không mở được file nhãn: " + path);
    std::string line;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        out.push_back(line);
    }
    return out;
}

namespace {

float iou(const Detection& a, const Detection& b) {
    float iw = std::max(0.f, std::min(a.x2, b.x2) - std::max(a.x1, b.x1));
    float ih = std::max(0.f, std::min(a.y2, b.y2) - std::max(a.y1, b.y1));
    float inter = iw * ih;
    float uni = (a.x2 - a.x1) * (a.y2 - a.y1) + (b.x2 - b.x1) * (b.y2 - b.y1) - inter;
    return uni > 0 ? inter / uni : 0.f;
}

}  // namespace

std::vector<Detection> nms(std::vector<Detection> dets, float iouThreshold) {
    std::sort(dets.begin(), dets.end(),
              [](const Detection& a, const Detection& b) { return a.score > b.score; });
    std::vector<Detection> keep;
    std::vector<bool> dead(dets.size(), false);
    for (size_t i = 0; i < dets.size(); ++i) {
        if (dead[i]) continue;
        keep.push_back(dets[i]);
        for (size_t j = i + 1; j < dets.size(); ++j) {
            if (!dead[j] && dets[j].classId == dets[i].classId && iou(dets[i], dets[j]) > iouThreshold)
                dead[j] = true;
        }
    }
    return keep;
}

void clampToImage(Detection& d, int w, int h) {
    d.x1 = std::clamp(d.x1, 0.f, static_cast<float>(w));
    d.x2 = std::clamp(d.x2, 0.f, static_cast<float>(w));
    d.y1 = std::clamp(d.y1, 0.f, static_cast<float>(h));
    d.y2 = std::clamp(d.y2, 0.f, static_cast<float>(h));
}

uint32_t classColor(int classId) {
    static const uint32_t kColors[] = {0xFF3838, 0x00C2FF, 0x31FF6E, 0xFFB21D, 0xCB38FF,
                                       0xFF37C7, 0x48F90A, 0xFFFF00, 0x00FFFF, 0xFF8000};
    return kColors[(classId < 0 ? 0 : classId) % (sizeof(kColors) / sizeof(kColors[0]))];
}

void applyLabels(std::vector<Detection>& dets, const std::vector<std::string>& labels) {
    for (auto& d : dets) {
        if (d.classId >= 0 && d.classId < static_cast<int>(labels.size())) d.label = labels[d.classId];
    }
}

void checkClasses(const std::vector<std::string>& classes, const std::vector<std::string>& labels) {
    for (const auto& c : classes) {
        if (std::find(labels.begin(), labels.end(), c) == labels.end())
            throw std::runtime_error("classes: lớp '" + c + "' không có trong file nhãn");
    }
}

void keepClasses(std::vector<Detection>& dets, const std::vector<std::string>& classes) {
    if (classes.empty()) return;
    dets.erase(std::remove_if(dets.begin(), dets.end(),
                              [&](const Detection& d) {
                                  return std::find(classes.begin(), classes.end(), d.label) == classes.end();
                              }),
               dets.end());
}

}  // namespace detect
