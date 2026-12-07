#pragma once

// =============================================================================
// rknn_model.hpp - Bọc librknnrt, dùng chung cho mọi model .rknn
//
// Không biết gì về YOLO hay SSD: chỉ nạp model, cho biết kích thước vào/ra,
// nhận ảnh qua dma-buf fd (zero-copy: RGA ghi, NPU đọc thẳng, CPU không chạm)
// và trả output thô (int8 + zp/scale) để lớp Detector tự giải.
// =============================================================================

#include <rknn_api.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "image/dma_buffer.hpp"

namespace detect {

class RknnModel {
public:
    // Nạp file .rknn. Ném std::runtime_error nếu lỗi.
    explicit RknnModel(const std::string& path);
    ~RknnModel();

    RknnModel(const RknnModel&) = delete;
    RknnModel& operator=(const RknnModel&) = delete;

    // Context mới dùng chung trọng số với model này (không nạp lại file)
    std::unique_ptr<RknnModel> dup() const;

    // Kích thước ảnh vào (NHWC uint8)
    int inputWidth() const { return inW_; }
    int inputHeight() const { return inH_; }
    int inputChannels() const { return inC_; }

    // Thông tin các output (dims, fmt, zp, scale)
    size_t numOutputs() const { return outAttrs_.size(); }
    const rknn_tensor_attr& outputAttr(size_t i) const { return outAttrs_[i]; }

    // Chạy model với ảnh trong dma-buf (đúng kích thước input). false nếu lỗi.
    // Mỗi fd chỉ đăng ký với NPU 1 lần (lần đầu gặp), các lần sau dùng lại.
    bool run(const image::DmaBuffer& in);

    // Output của lần run() gần nhất, giữ nguyên int8 (want_float=0).
    // Hợp lệ tới khi Outputs bị hủy.
    class Outputs {
    public:
        Outputs(rknn_context ctx, size_t n);
        ~Outputs();
        Outputs(const Outputs&) = delete;
        Outputs& operator=(const Outputs&) = delete;
        bool ok() const { return ok_; }
        const int8_t* data(size_t i) const { return static_cast<const int8_t*>(outs_[i].buf); }
        size_t size(size_t i) const { return outs_[i].size; }

    private:
        rknn_context ctx_;
        std::vector<rknn_output> outs_;
        bool ok_ = false;
    };
    Outputs outputs() const { return Outputs(ctx_, outAttrs_.size()); }

    const std::string& path() const { return path_; }

private:
    RknnModel(const RknnModel& base, rknn_context dupCtx);   // dùng bởi dup()
    void queryIo();

    std::string path_;
    rknn_context ctx_ = 0;
    rknn_tensor_attr inAttr_{};
    std::vector<rknn_tensor_attr> outAttrs_;
    int inW_ = 0, inH_ = 0, inC_ = 0;
    std::map<int, rknn_tensor_mem*> inMems_;   // fd → bộ nhớ đã đăng ký với NPU
};

}  // namespace detect
