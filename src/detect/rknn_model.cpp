// =============================================================================
// rknn_model.cpp - Nạp model, hỏi kích thước vào/ra, chạy NPU với input dma-buf
// =============================================================================

#include "detect/rknn_model.hpp"

#include <fstream>
#include <iterator>
#include <stdexcept>

#include "camera/log.hpp"

namespace detect {

namespace {

const char* fmtName(rknn_tensor_format f) {
    switch (f) {
        case RKNN_TENSOR_NCHW: return "NCHW";
        case RKNN_TENSOR_NHWC: return "NHWC";
        default: return "khác";
    }
}

std::string dimsStr(const rknn_tensor_attr& a) {
    std::string s;
    for (uint32_t i = 0; i < a.n_dims; ++i) s += (i ? "x" : "") + std::to_string(a.dims[i]);
    return s;
}

}  // namespace

RknnModel::RknnModel(const std::string& path) : path_(path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("không mở được model: " + path);
    std::vector<char> blob((std::istreambuf_iterator<char>(f)), {});

    // rknn_init copy dữ liệu model vào bộ nhớ riêng → blob hủy sau đó cũng được
    int ret = rknn_init(&ctx_, blob.data(), static_cast<uint32_t>(blob.size()), 0, nullptr);
    if (ret != RKNN_SUCC) {
        ctx_ = 0;
        throw std::runtime_error("rknn_init lỗi " + std::to_string(ret) + ": " + path +
                                 " (file .rknn có đúng cho RK356X không?)");
    }
    try {
        queryIo();
    } catch (...) {
        rknn_destroy(ctx_);
        throw;
    }

    rknn_sdk_version v{};
    rknn_query(ctx_, RKNN_QUERY_SDK_VERSION, &v, sizeof(v));
    std::string outs;
    for (const auto& a : outAttrs_) outs += std::string(outs.empty() ? "" : ", ") + dimsStr(a) + " " + fmtName(a.fmt);
    camera::logLine(std::string("[npu] nạp ") + path + "  (runtime " + v.api_version + ", driver " +
                    v.drv_version + ")");
    camera::logLine("[npu]   vào " + std::to_string(inW_) + "x" + std::to_string(inH_) + "x" +
                    std::to_string(inC_) + "  ra " + std::to_string(outAttrs_.size()) + ": " + outs);
}

RknnModel::RknnModel(const RknnModel& base, rknn_context dupCtx)
    : path_(base.path_), ctx_(dupCtx) {
    queryIo();
}

std::unique_ptr<RknnModel> RknnModel::dup() const {
    rknn_context in = ctx_, out = 0;
    int ret = rknn_dup_context(&in, &out);
    if (ret != RKNN_SUCC) throw std::runtime_error("rknn_dup_context lỗi " + std::to_string(ret));
    return std::unique_ptr<RknnModel>(new RknnModel(*this, out));
}

void RknnModel::queryIo() {
    rknn_input_output_num io{};
    if (rknn_query(ctx_, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io)) != RKNN_SUCC)
        throw std::runtime_error("rknn_query IN_OUT_NUM lỗi");
    if (io.n_input != 1)
        throw std::runtime_error("model có " + std::to_string(io.n_input) + " input, chỉ hỗ trợ 1 (ảnh)");

    inAttr_ = {};
    inAttr_.index = 0;
    rknn_query(ctx_, RKNN_QUERY_INPUT_ATTR, &inAttr_, sizeof(inAttr_));
    if (inAttr_.fmt == RKNN_TENSOR_NCHW) {
        inC_ = inAttr_.dims[1]; inH_ = inAttr_.dims[2]; inW_ = inAttr_.dims[3];
    } else {
        inH_ = inAttr_.dims[1]; inW_ = inAttr_.dims[2]; inC_ = inAttr_.dims[3];
    }
    if (inC_ != 3) throw std::runtime_error("model cần ảnh " + std::to_string(inC_) + " kênh, chỉ hỗ trợ 3");

    outAttrs_.assign(io.n_output, rknn_tensor_attr{});
    for (uint32_t i = 0; i < io.n_output; ++i) {
        outAttrs_[i].index = i;
        rknn_query(ctx_, RKNN_QUERY_OUTPUT_ATTR, &outAttrs_[i], sizeof(outAttrs_[i]));
    }

    // Ảnh vào do RGA tạo: uint8, NHWC (RGBRGB...). NPU tự chuẩn hóa (mean/std ghi trong model).
    inAttr_.type = RKNN_TENSOR_UINT8;
    inAttr_.fmt = RKNN_TENSOR_NHWC;
}

RknnModel::~RknnModel() {
    for (auto& kv : inMems_) rknn_destroy_mem(ctx_, kv.second);
    if (ctx_) rknn_destroy(ctx_);
}

bool RknnModel::run(const image::DmaBuffer& in) {
    // Đăng ký dma-buf với NPU lần đầu gặp fd này (mỗi DetectWorker có vài buffer quay vòng)
    auto it = inMems_.find(in.fd());
    if (it == inMems_.end()) {
        if (in.size() < inAttr_.size_with_stride) {
            camera::logLine("[npu] buffer vào quá nhỏ: " + std::to_string(in.size()) + " < " +
                            std::to_string(inAttr_.size_with_stride), true);
            return false;
        }
        rknn_tensor_mem* mem = rknn_create_mem_from_fd(ctx_, in.fd(), in.data(),
                                                       inAttr_.size_with_stride, 0);
        if (!mem) {
            camera::logLine("[npu] rknn_create_mem_from_fd lỗi", true);
            return false;
        }
        it = inMems_.emplace(in.fd(), mem).first;
    }

    // Chọn buffer vào cho lần chạy này rồi chạy (đồng bộ, ~50 ms với YOLOv5s 640)
    if (rknn_set_io_mem(ctx_, it->second, &inAttr_) != RKNN_SUCC) return false;
    return rknn_run(ctx_, nullptr) == RKNN_SUCC;
}

RknnModel::Outputs::Outputs(rknn_context ctx, size_t n) : ctx_(ctx), outs_(n) {
    for (auto& o : outs_) {
        o = {};
        o.want_float = 0;   // giữ int8: chỉ đổi sang float các ô vượt ngưỡng → nhanh hơn nhiều
    }
    ok_ = rknn_outputs_get(ctx_, static_cast<uint32_t>(n), outs_.data(), nullptr) == RKNN_SUCC;
}

RknnModel::Outputs::~Outputs() {
    if (ok_) rknn_outputs_release(ctx_, static_cast<uint32_t>(outs_.size()), outs_.data());
}

}  // namespace detect
