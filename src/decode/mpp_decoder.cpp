// =============================================================================
// mpp_decoder.cpp - Giải mã H.264 / H.265 bằng Rockchip MPP (phần cứng rkvdec)
//
// Trình tự dùng MPP API:
//
//   mpp_create → control(SPLIT_MODE) → mpp_init(DEC, codec)
//        │
//        ▼  mỗi khung nén
//   decode_put_packet ──► (phần cứng giải mã, bất đồng bộ) ──► decode_get_frame
//                                                                   │
//          ┌────────────────────────────────────────────────────────┤
//          ▼ khung đầu tiên luôn là "info change" (chưa có ảnh):     ▼ khung bình thường
//   tạo buffer group theo kích thước báo về,                  NV12 trong dma-buf
//   gửi INFO_CHANGE_READY → từ đây mới ra ảnh thật             → gọi callback
//
// Lưu ý độ trễ: put/get là bất đồng bộ. Ngay sau khi put, khung thường chưa giải
// mã xong, nên ảnh của khung N thường được lấy ra ở lần gọi decode() thứ N+1
// (trễ 1 khung, ~40 ms ở 25 fps). Muốn bỏ độ trễ này thì cần một luồng riêng
// chờ decode_get_frame (làm sau, khi ghép RGA/NPU).
// =============================================================================

#include "decode/mpp_decoder.hpp"

#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_packet.h>
#include <rockchip/rk_mpi.h>

#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

#include "camera/log.hpp"

namespace decode {

namespace {

// Header để ctx_/mpi_/group_ ở dạng void* (cho file .hpp khỏi phải include rk_mpi.h).
// Mấy hàm nhỏ này ép kiểu lại cho đỡ rối mắt.
inline MppCtx         asCtx(void* p)   { return static_cast<MppCtx>(p); }
inline MppApi*        asApi(void* p)   { return static_cast<MppApi*>(p); }
inline MppBufferGroup asGroup(void* p) { return static_cast<MppBufferGroup>(p); }

// Số buffer tối đa cho khung ra. H.265 cần giữ tới 16 khung tham chiếu (DPB),
// cộng thêm vài khung đang nằm ở phía người dùng (callback, RGA...).
constexpr int kMaxFrameBuffers = 24;

// -----------------------------------------------------------------------------
// Gói có chứa dữ liệu ảnh (VCL NAL = slice) không?
//
// Camera Tapo gửi một số gói CHỈ có SEI (dữ liệu phụ, không có ảnh) với timestamp
// riêng, nên h265parse đưa ra ~27 gói/s trong khi camera chỉ có 15 khung/s.
// Đưa các gói này vào MPP sẽ làm nó in lỗi "h265d_decode_nal_sei ret -1004"
// liên tục. Bỏ qua chúng là an toàn vì không có ảnh nào bên trong.
//
// Byte-stream: mỗi NAL bắt đầu bằng start code 00 00 01 (hoặc 00 00 00 01).
//   H.265: loại NAL = (byte đầu >> 1) & 0x3F, VCL là 0..31
//   H.264: loại NAL =  byte đầu & 0x1F,       VCL là 1..5
// -----------------------------------------------------------------------------
bool hasVclNal(const uint8_t* d, size_t n, bool h265) {
    for (size_t i = 0; i + 3 < n; ++i) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            const uint8_t h = d[i + 3];
            const int type = h265 ? ((h >> 1) & 0x3F) : (h & 0x1F);
            if (h265 ? (type <= 31) : (type >= 1 && type <= 5)) return true;
            i += 3;   // nhảy qua start code
        }
    }
    return false;
}

}  // namespace

// -----------------------------------------------------------------------------
// Khởi tạo decoder cho một codec
// -----------------------------------------------------------------------------
MppDecoder::MppDecoder(const std::string& codec) {
    MppCodingType type;
    if (codec == "h264")      type = MPP_VIDEO_CodingAVC;
    else if (codec == "h265") type = MPP_VIDEO_CodingHEVC;
    else throw std::runtime_error("MppDecoder: chưa hỗ trợ codec '" + codec + "'");
    h265_ = (type == MPP_VIDEO_CodingHEVC);

    MppCtx ctx = nullptr;
    MppApi* mpi = nullptr;
    if (mpp_create(&ctx, &mpi) != MPP_OK)
        throw std::runtime_error("MppDecoder: mpp_create lỗi (kiểm tra /dev/mpp_service)");
    ctx_ = ctx;
    mpi_ = mpi;

    // split mode = 0: dữ liệu vào ĐÃ là từng khung trọn vẹn (h265parse alignment=au),
    // MPP không cần tự tìm ranh giới khung. Phải đặt TRƯỚC mpp_init.
    RK_U32 split = 0;
    mpi->control(ctx, MPP_DEC_SET_PARSER_SPLIT_MODE, &split);

    if (mpp_init(ctx, MPP_CTX_DEC, type) != MPP_OK) {
        mpp_destroy(ctx);
        ctx_ = mpi_ = nullptr;
        throw std::runtime_error("MppDecoder: mpp_init lỗi cho codec " + codec);
    }
    camera::logLine("[mpp] decoder " + codec + " sẵn sàng");
}

MppDecoder::~MppDecoder() {
    if (ctx_) {
        asApi(mpi_)->reset(asCtx(ctx_));   // bỏ mọi khung còn trong hàng đợi
        mpp_destroy(asCtx(ctx_));          // hủy decoder trước...
    }
    if (group_) mpp_buffer_group_put(asGroup(group_));   // ...rồi mới trả buffer group
}

// -----------------------------------------------------------------------------
// Đưa 1 khung nén vào và lấy ra các khung đã giải mã xong
// -----------------------------------------------------------------------------
bool MppDecoder::decode(const uint8_t* data, size_t size, int64_t ptsNs, const FrameCallback& cb) {
    // Gói không có ảnh (chỉ SEI...) → bỏ qua, nhưng vẫn lấy khung đã xong ra
    if (!hasVclNal(data, size, h265_)) {
        ++skipped_;
        drainFrames(cb);
        return true;
    }

    MppPacket pkt = nullptr;
    // mpp_packet_init chỉ "bọc" con trỏ, không copy. decode_put_packet sẽ copy
    // vào bộ nhớ của MPP khi nhận thành công, nên data chỉ cần sống tới hết hàm này.
    if (mpp_packet_init(&pkt, const_cast<uint8_t*>(data), size) != MPP_OK) {
        ++errors_;
        return false;
    }
    mpp_packet_set_pts(pkt, ptsNs);

    bool accepted = false;
    // Chờ tối đa ~50 ms. Không chờ lâu hơn vì hàm này chạy trên luồng nhận khung:
    // nếu decoder kẹt (ví dụ luồng 4:4:4 mà phần cứng không hỗ trợ), chờ lâu sẽ
    // làm chậm cả việc nhận khung.
    for (int tries = 0; tries < 50; ++tries) {
        if (asApi(mpi_)->decode_put_packet(asCtx(ctx_), pkt) == MPP_OK) {
            accepted = true;
            break;
        }
        // Hàng đợi vào đầy: thường do khung ra chưa được lấy → lấy bớt rồi thử lại
        drainFrames(cb);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    mpp_packet_deinit(&pkt);

    if (!accepted) {
        ++errors_;
        // Chỉ báo lần đầu của mỗi đợt kẹt, tránh in mỗi khung một dòng
        if (!stalled_)
            camera::logLine("[mpp] decoder không nhận gói dữ liệu (hàng đợi đầy). "
                            "Luồng có đúng H.264/H.265 4:2:0 8-bit không?", true);
        stalled_ = true;
    } else if (stalled_) {
        camera::logLine("[mpp] decoder nhận dữ liệu trở lại");
        stalled_ = false;
    }

    drainFrames(cb);
    return accepted;
}

// -----------------------------------------------------------------------------
// Lấy hết khung đã giải mã xong (không chờ). Mỗi khung có ảnh → gọi cb.
// -----------------------------------------------------------------------------
void MppDecoder::drainFrames(const FrameCallback& cb) {
    for (;;) {
        MppFrame frame = nullptr;
        if (asApi(mpi_)->decode_get_frame(asCtx(ctx_), &frame) != MPP_OK || !frame) break;

        if (mpp_frame_get_info_change(frame)) {
            // Lần đầu (hoặc camera đổi độ phân giải): khung này chỉ mang thông tin,
            // chưa có ảnh. Phải chuẩn bị buffer rồi báo MPP chạy tiếp.
            handleInfoChange(frame);
        } else if (mpp_frame_get_errinfo(frame) || mpp_frame_get_discard(frame)) {
            // Khung hỏng: thường gặp ngay sau khi kết nối (bắt đầu giữa chừng,
            // thiếu khung tham chiếu) hoặc khi mạng rớt gói. Bỏ qua.
            ++errors_;
        } else if (MppBuffer buf = mpp_frame_get_buffer(frame)) {
            DecodedFrame f;
            f.width     = static_cast<int>(mpp_frame_get_width(frame));
            f.height    = static_cast<int>(mpp_frame_get_height(frame));
            f.horStride = static_cast<int>(mpp_frame_get_hor_stride(frame));
            f.verStride = static_cast<int>(mpp_frame_get_ver_stride(frame));
            f.fd        = mpp_buffer_get_fd(buf);
            f.ptr       = static_cast<const uint8_t*>(mpp_buffer_get_ptr(buf));
            f.size      = mpp_buffer_get_size(buf);
            f.ptsNs     = mpp_frame_get_pts(frame);

            ++framesOut_;
            if (cb) cb(f);
        }
        // Khung EOS (không có buffer) rơi vào đây và chỉ cần giải phóng

        mpp_frame_deinit(&frame);   // trả khung (và buffer) về cho MPP
    }
}

// -----------------------------------------------------------------------------
// Info change: MPP báo kích thước ảnh và kích thước buffer cần cho mỗi khung.
// Ta tạo (hoặc dọn lại) buffer group với đúng kích thước đó.
// -----------------------------------------------------------------------------
void MppDecoder::handleInfoChange(void* frm) {
    MppFrame frame = static_cast<MppFrame>(frm);
    const size_t bufSize = mpp_frame_get_buf_size(frame);

    camera::logLine("[mpp] info change: " +
                    std::to_string(mpp_frame_get_width(frame)) + "x" +
                    std::to_string(mpp_frame_get_height(frame)) + "  stride " +
                    std::to_string(mpp_frame_get_hor_stride(frame)) + "x" +
                    std::to_string(mpp_frame_get_ver_stride(frame)) + "  buf " +
                    std::to_string(bufSize / 1024) + " KB");

    if (!group_) {
        // Buffer kiểu DRM = dma-buf: có fd để RGA/NPU dùng thẳng, không copy.
        // DMA32: cấp phát dưới 4 GB. RGA2 của RK3566 KHÔNG đọc được bộ nhớ trên 4 GB
        // (kernel báo "RGA_MMU unsupported memory larger than 4G"); thiếu cờ này thì
        // khung nào rơi vào buffer trên 4 GB sẽ bị RGA từ chối.
        MppBufferGroup grp = nullptr;
        const auto type = static_cast<MppBufferType>(MPP_BUFFER_TYPE_DRM | MPP_BUFFER_FLAGS_DMA32);
        if (mpp_buffer_group_get_internal(&grp, type) != MPP_OK) {
            camera::logLine("[mpp] không tạo được buffer group", true);
            return;
        }
        group_ = grp;
        asApi(mpi_)->control(asCtx(ctx_), MPP_DEC_SET_EXT_BUF_GROUP, grp);
    } else {
        // Đã có group (đổi độ phân giải giữa chừng) → bỏ buffer cũ, sai kích thước
        mpp_buffer_group_clear(asGroup(group_));
    }

    // Giới hạn số buffer để RAM không tăng mãi nếu phía sau xử lý chậm
    mpp_buffer_group_limit_config(asGroup(group_), bufSize, kMaxFrameBuffers);

    // Báo MPP: buffer đã sẵn sàng, giải mã tiếp
    asApi(mpi_)->control(asCtx(ctx_), MPP_DEC_SET_INFO_CHANGE_READY, nullptr);
}

// -----------------------------------------------------------------------------
// Ghi NV12 ra file, bỏ phần đệm: Y = height dòng × width byte, UV = height/2 dòng
// -----------------------------------------------------------------------------
bool writeNv12(const DecodedFrame& f, const std::string& path) {
    if (!f.ptr) return false;
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;

    const uint8_t* y  = f.ptr;
    const uint8_t* uv = f.ptr + static_cast<size_t>(f.horStride) * f.verStride;   // UV nằm sau verStride dòng Y
    for (int r = 0; r < f.height; ++r)     std::fwrite(y  + static_cast<size_t>(r) * f.horStride, 1, f.width, fp);
    for (int r = 0; r < f.height / 2; ++r) std::fwrite(uv + static_cast<size_t>(r) * f.horStride, 1, f.width, fp);

    std::fclose(fp);
    return true;
}

}  // namespace decode
