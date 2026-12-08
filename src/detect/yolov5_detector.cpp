// =============================================================================
// yolov5_detector.cpp - YOLOv5 (bản Rockchip rknn_model_zoo, 3 đầu ra int8)
//
// Mỗi đầu ra i (stride 8 / 16 / 32) có dạng NCHW [1, 3*(5+N), H, W]:
//   3 anchor × (x, y, w, h, objectness, N điểm lớp), chưa qua sigmoid.
// File này CHỈ chứa phần giải output thành Detection. Nạp model, chạy NPU,
// NMS, nhãn... đều dùng code chung (RknnModel, postprocess).
// Mẫu để viết model khác: copy file này, đổi decode(), đăng ký trong factory.
// =============================================================================

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "detect/detector.hpp"
#include "detect/postprocess.hpp"
#include "detect/rknn_model.hpp"
#include "detectors.hpp"

namespace detect {

namespace {

// Anchor mặc định của YOLOv5 (COCO), theo stride 8, 16, 32
constexpr int kAnchors[3][6] = {
    {10, 13, 16, 30, 33, 23}, {30, 61, 62, 45, 59, 119}, {116, 90, 156, 198, 373, 326}};

inline float sigmoid(float x) { return 1.f / (1.f + std::exp(-x)); }

class Yolov5Detector : public Detector {
public:
    Yolov5Detector(camera::ModelConfig cfg, std::unique_ptr<RknnModel> model,
                   std::vector<std::string> labels)
        : Detector(std::move(cfg)), model_(std::move(model)), labels_(std::move(labels)) {
        if (model_->numOutputs() != 3)
            throw std::runtime_error("yolov5: cần 3 output, model có " +
                                     std::to_string(model_->numOutputs()));
        for (size_t i = 0; i < 3; ++i) {
            const auto& a = model_->outputAttr(i);
            if (a.n_dims != 4 || a.fmt != RKNN_TENSOR_NCHW || a.type != RKNN_TENSOR_INT8)
                throw std::runtime_error("yolov5: output " + std::to_string(i) +
                                         " phải là int8 NCHW 4 chiều");
            if (a.dims[1] % 3 != 0 || a.dims[1] / 3 < 6)
                throw std::runtime_error("yolov5: số kênh output không hợp lệ");
        }
        numClasses_ = static_cast<int>(model_->outputAttr(0).dims[1]) / 3 - 5;
    }

    InputSpec input() const override {
        return {model_->inputWidth(), model_->inputHeight(), image::PixelFormat::RGB888,
                image::Fit::Letterbox};
    }

    std::unique_ptr<Detector> clone() const override {
        return std::make_unique<Yolov5Detector>(cfg_, model_->dup(), labels_);
    }

    std::vector<Detection> detect(const image::DmaBuffer& in, const InputMapping& map) override {
        if (!model_->run(in)) return {};
        RknnModel::Outputs out = model_->outputs();
        if (!out.ok()) return {};

        std::vector<Detection> cand;
        for (size_t i = 0; i < 3; ++i) decode(i, out.data(i), map, cand);

        std::vector<Detection> dets = nms(std::move(cand), cfg_.nms);
        for (auto& d : dets) clampToImage(d, map.srcW, map.srcH);
        applyLabels(dets, labels_);
        keepClasses(dets, cfg_.classes);
        return dets;
    }

private:
    // Giải 1 đầu ra. So ngưỡng trên giá trị int8 thô trước, chỉ đổi sang float
    // ở các ô có khả năng chứa vật thể (~vài chục / 25200 ô) → nhanh.
    void decode(size_t i, const int8_t* p, const InputMapping& map, std::vector<Detection>& cand) const {
        const auto& a = model_->outputAttr(i);
        const int gh = a.dims[2], gw = a.dims[3], plane = gh * gw;
        const int zp = a.zp;
        const float sc = a.scale;
        const int stride = model_->inputHeight() / gh;
        const int nc = numClasses_;

        // objectness >= conf  ⇔  logit >= log(conf / (1 - conf))
        const float conf = std::max(cfg_.conf, 1e-4f);
        const float logitThr = std::log(conf / (1 - conf));
        const int8_t qThr = static_cast<int8_t>(
            std::clamp(std::round(logitThr / sc + zp), -128.f, 127.f));
        auto dq = [&](int8_t v) { return (v - zp) * sc; };

        for (int an = 0; an < 3; ++an) {
            const int8_t* base = p + an * (nc + 5) * plane;
            for (int cell = 0; cell < plane; ++cell) {
                if (base[4 * plane + cell] < qThr) continue;
                int best = 0;
                int8_t bv = base[5 * plane + cell];
                for (int c = 1; c < nc; ++c) {
                    int8_t v = base[(5 + c) * plane + cell];
                    if (v > bv) { bv = v; best = c; }
                }
                float score = sigmoid(dq(base[4 * plane + cell])) * sigmoid(dq(bv));
                if (score < cfg_.conf) continue;

                const int gy = cell / gw, gx = cell % gw;
                float bx = (sigmoid(dq(base[cell])) * 2 - 0.5f + gx) * stride;
                float by = (sigmoid(dq(base[plane + cell])) * 2 - 0.5f + gy) * stride;
                float bw = std::pow(sigmoid(dq(base[2 * plane + cell])) * 2, 2.f) * kAnchors[i][an * 2];
                float bh = std::pow(sigmoid(dq(base[3 * plane + cell])) * 2, 2.f) * kAnchors[i][an * 2 + 1];

                Detection d;   // tọa độ trong ảnh vào model → đổi về ảnh gốc
                d.x1 = map.toSrcX(bx - bw / 2);
                d.y1 = map.toSrcY(by - bh / 2);
                d.x2 = map.toSrcX(bx + bw / 2);
                d.y2 = map.toSrcY(by + bh / 2);
                d.score = score;
                d.classId = best;
                cand.push_back(d);
            }
        }
    }

    std::unique_ptr<RknnModel> model_;
    std::vector<std::string> labels_;
    int numClasses_ = 80;
};

}  // namespace

std::unique_ptr<Detector> makeYolov5(const camera::ModelConfig& cfg) {
    auto model = std::make_unique<RknnModel>(cfg.path);
    auto labels = loadLabels(cfg.labels);
    checkClasses(cfg.classes, labels);
    return std::make_unique<Yolov5Detector>(cfg, std::move(model), std::move(labels));
}

}  // namespace detect
