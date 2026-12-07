#pragma once

// =============================================================================
// mpp_decoder.hpp - Giải mã H.264 / H.265 bằng phần cứng Rockchip MPP
//
//   EncodedFrame (byte-stream, 1 khung) ──► MppDecoder::decode() ──► DecodedFrame (NV12)
//
// Module này KHÔNG phụ thuộc GStreamer hay module camera: chỉ nhận con trỏ dữ liệu
// nén, nên dùng được cho mọi nguồn (RTSP, file .h265, ...).
//
// Cách dùng:
//   decode::MppDecoder dec("h265");
//   dec.decode(data, size, ptsNs, [](const decode::DecodedFrame& f) {
//       // f.fd: dma-buf fd → đưa thẳng cho RGA / NPU, không copy qua CPU
//       // f.ptr: đọc được bằng CPU (chậm hơn, chỉ dùng khi debug)
//   });
//
// Luồng: mỗi MppDecoder chỉ được gọi từ MỘT luồng (luồng của pipeline::DecodeWorker).
// =============================================================================

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace decode {

// Một khung đã giải mã, định dạng NV12 (YUV420SP):
//
//   ┌──────────── horStride ────────────┐
//   │ Y Y Y Y ... (width) ...   │ đệm    │  height dòng
//   │ ...                       │        │
//   ├───────────────────────────┘        │  (tới verStride dòng)
//   │ U V U V ... (width) ...   │ đệm    │  height/2 dòng
//   └────────────────────────────────────┘
//
// Chỉ hợp lệ TRONG callback: sau khi callback trả về, bộ nhớ quay lại pool của MPP
// và bị ghi đè bởi khung sau. Muốn giữ lại thì phải copy.
struct DecodedFrame {
    int width  = 0;        // kích thước ảnh thật
    int height = 0;
    int horStride = 0;     // số byte mỗi dòng trong bộ nhớ (>= width, căn lề cho phần cứng)
    int verStride = 0;     // số dòng của mặt Y trong bộ nhớ (>= height)
    int fd = -1;           // dma-buf fd của buffer → dùng cho RGA (zero-copy)
    const uint8_t* ptr = nullptr;   // địa chỉ CPU đọc được (Y ở đầu, UV ở ptr + horStride*verStride)
    size_t size = 0;       // kích thước buffer (byte)
    int64_t ptsNs = -1;    // pts lấy từ EncodedFrame đưa vào
};

class MppDecoder {
public:
    using FrameCallback = std::function<void(const DecodedFrame&)>;

    // codec: "h264" hoặc "h265". Ném std::runtime_error nếu MPP khởi tạo lỗi.
    explicit MppDecoder(const std::string& codec);
    ~MppDecoder();

    // Giữ handle của MPP bên trong → cấm copy
    MppDecoder(const MppDecoder&) = delete;
    MppDecoder& operator=(const MppDecoder&) = delete;

    // Đưa 1 khung nén vào. Mỗi khung giải mã xong (0, 1 hoặc nhiều) gọi cb một lần.
    // Trả về false nếu MPP từ chối gói dữ liệu.
    bool decode(const uint8_t* data, size_t size, int64_t ptsNs, const FrameCallback& cb);

    // Thống kê (đọc từ luồng gọi decode)
    uint64_t framesOut() const { return framesOut_; }   // khung giải mã thành công
    uint64_t errors()    const { return errors_; }      // khung lỗi / bị bỏ
    uint64_t skipped()   const { return skipped_; }     // gói không có ảnh (chỉ SEI...), không đưa vào MPP

private:
    void drainFrames(const FrameCallback& cb);   // lấy hết khung MPP đã giải mã xong
    void handleInfoChange(void* frame);          // lần đầu hoặc khi đổi độ phân giải

    void* ctx_ = nullptr;     // MppCtx       (để void* cho header khỏi kéo rk_mpi.h)
    void* mpi_ = nullptr;     // MppApi*
    void* group_ = nullptr;   // MppBufferGroup chứa các buffer khung ra

    bool h265_ = true;        // codec đang dùng, để nhận biết loại NAL
    bool stalled_ = false;    // đang trong đợt decoder không nhận gói (để không spam log)

    uint64_t framesOut_ = 0;
    uint64_t errors_ = 0;
    uint64_t skipped_ = 0;
};

// Ghi 1 khung NV12 ra file, bỏ phần đệm stride → file chuẩn width x height.
// Xem bằng: ffmpeg -f rawvideo -pix_fmt nv12 -s WxH -i file.nv12 out.png
bool writeNv12(const DecodedFrame& f, const std::string& path);

}  // namespace decode
