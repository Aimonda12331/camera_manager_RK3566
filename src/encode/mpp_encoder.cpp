// =============================================================================
// mpp_encoder.cpp - Cấu hình và gọi bộ mã hóa H.264 của MPP
// =============================================================================

#include "encode/mpp_encoder.hpp"

#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_log.h>
#include <rockchip/mpp_packet.h>
#include <rockchip/rk_mpi.h>
#include <rockchip/rk_venc_cfg.h>

#include <stdexcept>
#include <string>

#include "camera/log.hpp"

namespace encode {

namespace {
inline MppCtx ctx(void* p) { return static_cast<MppCtx>(p); }
inline MppApi* api(void* p) { return static_cast<MppApi*>(p); }
}  // namespace

MppEncoder::MppEncoder(const EncoderConfig& cfg) : cfg_(cfg) {
    // Bộ điều khiển bitrate của MPP in "fps chg ..." (mức info) mỗi khi fps camera dao động.
    // Chỉ giữ cảnh báo + lỗi. Lưu ý: áp dụng cho cả tiến trình (cả decoder).
    mpp_set_log_level(MPP_LOG_WARN);
    MppCtx c = nullptr;
    MppApi* m = nullptr;
    if (mpp_create(&c, &m) != MPP_OK) throw std::runtime_error("MppEncoder: mpp_create lỗi");
    ctx_ = c;
    mpi_ = m;
    if (mpp_init(c, MPP_CTX_ENC, MPP_VIDEO_CodingAVC) != MPP_OK) {
        mpp_destroy(c);
        throw std::runtime_error("MppEncoder: mpp_init lỗi");
    }

    // encode_get_packet chờ tới khi có gói (mã hóa đồng bộ, vài ms / khung)
    MppPollType block = MPP_POLL_BLOCK;
    m->control(c, MPP_SET_OUTPUT_TIMEOUT, &block);

    MppEncCfg ec = nullptr;
    mpp_enc_cfg_init(&ec);
    encCfg_ = ec;
    m->control(c, MPP_ENC_GET_CFG, ec);

    // Ảnh vào
    mpp_enc_cfg_set_s32(ec, "prep:width", cfg_.width);
    mpp_enc_cfg_set_s32(ec, "prep:height", cfg_.height);
    mpp_enc_cfg_set_s32(ec, "prep:hor_stride", cfg_.horStride);
    mpp_enc_cfg_set_s32(ec, "prep:ver_stride", cfg_.verStride);
    mpp_enc_cfg_set_s32(ec, "prep:format", MPP_FMT_YUV420SP);

    // Bitrate cố định (CBR): băng thông ổn định, hợp để phát qua mạng
    const int bps = cfg_.bitrateKbps * 1000;
    mpp_enc_cfg_set_s32(ec, "rc:mode", MPP_ENC_RC_MODE_CBR);
    mpp_enc_cfg_set_s32(ec, "rc:bps_target", bps);
    mpp_enc_cfg_set_s32(ec, "rc:bps_max", bps * 17 / 16);
    mpp_enc_cfg_set_s32(ec, "rc:bps_min", bps * 15 / 16);
    // fps camera thay đổi theo ánh sáng; "flex" cho bộ điều khiển bitrate theo fps thật
    mpp_enc_cfg_set_s32(ec, "rc:fps_in_flex", 1);
    mpp_enc_cfg_set_s32(ec, "rc:fps_in_num", cfg_.fps);
    mpp_enc_cfg_set_s32(ec, "rc:fps_in_denom", 1);
    mpp_enc_cfg_set_s32(ec, "rc:fps_out_flex", 1);
    mpp_enc_cfg_set_s32(ec, "rc:fps_out_num", cfg_.fps);
    mpp_enc_cfg_set_s32(ec, "rc:fps_out_denom", 1);
    mpp_enc_cfg_set_s32(ec, "rc:gop", cfg_.fps * cfg_.gopSeconds);

    // H.264 High profile, CABAC; level theo kích thước ảnh
    mpp_enc_cfg_set_s32(ec, "codec:type", MPP_VIDEO_CodingAVC);
    mpp_enc_cfg_set_s32(ec, "h264:profile", 100);
    mpp_enc_cfg_set_s32(ec, "h264:level", static_cast<long>(cfg_.width) * cfg_.height > 1920L * 1088 ? 50 : 41);
    mpp_enc_cfg_set_s32(ec, "h264:cabac_en", 1);
    mpp_enc_cfg_set_s32(ec, "h264:cabac_idc", 0);

    if (m->control(c, MPP_ENC_SET_CFG, ec) != MPP_OK) {
        mpp_enc_cfg_deinit(ec);
        mpp_destroy(c);
        throw std::runtime_error("MppEncoder: MPP_ENC_SET_CFG lỗi (kích thước / stride có hợp lệ không?)");
    }

    // SPS/PPS trước mỗi IDR: người xem vào giữa chừng / server khởi động lại vẫn giải mã được
    MppEncHeaderMode hm = MPP_ENC_HEADER_MODE_EACH_IDR;
    m->control(c, MPP_ENC_SET_HEADER_MODE, &hm);

    camera::logLine("[enc] h264 " + std::to_string(cfg_.width) + "x" + std::to_string(cfg_.height) +
                    " @" + std::to_string(cfg_.fps) + " " + std::to_string(cfg_.bitrateKbps) +
                    " kbit/s, IDR mỗi " + std::to_string(cfg_.gopSeconds) + " s");
}

MppEncoder::~MppEncoder() {
    if (ctx_) {
        api(mpi_)->reset(ctx(ctx_));
        mpp_destroy(ctx(ctx_));
    }
    if (encCfg_) mpp_enc_cfg_deinit(static_cast<MppEncCfg>(encCfg_));
    for (auto& kv : buffers_) mpp_buffer_put(static_cast<MppBuffer>(kv.second));
}

void* MppEncoder::importFd(int fd, size_t size) {
    auto it = buffers_.find(fd);
    if (it != buffers_.end()) return it->second;

    // Bọc dma-buf có sẵn (của RgaResizer) thành MppBuffer, không cấp phát / copy
    MppBufferInfo info{};
    info.type = MPP_BUFFER_TYPE_EXT_DMA;
    info.fd = fd;
    info.size = size;
    MppBuffer buf = nullptr;
    if (mpp_buffer_import(&buf, &info) != MPP_OK || !buf) return nullptr;
    buffers_[fd] = buf;
    return buf;
}

void MppEncoder::requestKeyframe() {
    api(mpi_)->control(ctx(ctx_), MPP_ENC_SET_IDR_FRAME, nullptr);
}

bool MppEncoder::encode(int fd, size_t size, int64_t ptsNs, const PacketCallback& cb) {
    MppBuffer buf = static_cast<MppBuffer>(importFd(fd, size));
    if (!buf) {
        if (!loggedError_) camera::logLine("[enc] không import được dma-buf fd=" + std::to_string(fd), true);
        loggedError_ = true;
        return false;
    }

    MppFrame frame = nullptr;
    mpp_frame_init(&frame);
    mpp_frame_set_width(frame, cfg_.width);
    mpp_frame_set_height(frame, cfg_.height);
    mpp_frame_set_hor_stride(frame, cfg_.horStride);
    mpp_frame_set_ver_stride(frame, cfg_.verStride);
    mpp_frame_set_fmt(frame, MPP_FMT_YUV420SP);
    mpp_frame_set_buffer(frame, buf);
    mpp_frame_set_pts(frame, ptsNs);

    bool ok = false;
    MppApi* m = api(mpi_);
    if (m->encode_put_frame(ctx(ctx_), frame) == MPP_OK) {
        MppPacket pkt = nullptr;
        if (m->encode_get_packet(ctx(ctx_), &pkt) == MPP_OK && pkt) {
            const size_t len = mpp_packet_get_length(pkt);
            // Cờ IDR nằm trong meta của gói
            RK_S32 intra = 0;
            MppMeta meta = mpp_packet_get_meta(pkt);
            if (meta) mpp_meta_get_s32(meta, KEY_OUTPUT_INTRA, &intra);
            if (len && cb) cb(static_cast<const uint8_t*>(mpp_packet_get_pos(pkt)), len, intra != 0, ptsNs);
            mpp_packet_deinit(&pkt);
            ok = true;
        }
    }
    mpp_frame_deinit(&frame);
    if (!ok && !loggedError_) {
        camera::logLine("[enc] mã hóa lỗi", true);
        loggedError_ = true;
    }
    return ok;
}

}  // namespace encode
