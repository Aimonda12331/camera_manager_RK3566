#pragma once

// =============================================================================
// decode_worker.hpp - Luồng giải mã riêng cho mỗi camera
//
//   luồng nhận (RtspSource)            luồng giải mã (DecodeWorker)
//   ───────────────────────            ──────────────────────────────────────────
//   khung nén ──submit()──► hàng đợi ──► MppDecoder ──► onFrame(DecodedFrame)
//              (copy, không chặn)  (8 khung)            (RGA, preview... chạy ở đây)
//
// Vì sao tách luồng: trước đây giải mã + RGA chạy ngay trong callback của luồng
// nhận. Thêm việc nặng (NPU ~55 ms / khung) vào đó sẽ làm luồng nhận đứng chờ,
// appsink đầy, mất gói và watchdog tưởng camera rớt.
//
// Khi luồng giải mã không theo kịp (hàng đợi đầy):
//   - KHÔNG chặn luồng nhận, bỏ khung mới tới.
//   - Đã bỏ 1 khung P thì các khung sau tham chiếu tới nó cũng hỏng → bỏ tiếp
//     cho tới khung I (keyframe) kế tiếp rồi mới nhận lại. Ảnh bị khựng chứ
//     không bị vỡ hình.
// =============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include "camera/encoded_frame.hpp"
#include "decode/mpp_decoder.hpp"
#include "pipeline/bounded_queue.hpp"

namespace pipeline {

class DecodeWorker {
public:
    using FrameCallback = std::function<void(const decode::DecodedFrame&)>;

    static constexpr size_t kDefaultQueue = 8;   // ~0,5 s ở 15 fps

    // name: tên camera (để in log). codec: "h264" | "h265".
    // onFrame: gọi trên LUỒNG GIẢI MÃ cho mỗi khung NV12 ra.
    // Ném std::runtime_error nếu MPP khởi tạo lỗi (chưa tạo luồng nào).
    DecodeWorker(std::string name, const std::string& codec, FrameCallback onFrame,
                 size_t queueCapacity = kDefaultQueue);
    ~DecodeWorker();   // = stop()

    DecodeWorker(const DecodeWorker&) = delete;
    DecodeWorker& operator=(const DecodeWorker&) = delete;

    // Gọi từ luồng nhận (chỉ MỘT luồng). Copy khung vào hàng đợi, không chặn.
    // false nếu khung bị bỏ (hàng đợi đầy hoặc đang chờ khung I).
    bool submit(const camera::EncodedFrame& f);

    // Dừng luồng giải mã, bỏ các khung còn trong hàng đợi. Gọi nhiều lần được.
    void stop();

    // Thống kê, gọi từ luồng nào cũng được
    uint64_t takeDropped() { return dropped_.exchange(0); }   // khung bị bỏ từ lần gọi trước
    size_t takeMaxDepth() { return queue_.takeMaxDepth(); }   // độ sâu hàng đợi lớn nhất

private:
    void run();

    std::string name_;
    decode::MppDecoder dec_;           // chỉ dùng trên luồng giải mã
    FrameCallback onFrame_;
    BoundedQueue<camera::EncodedFrame> queue_;

    bool waitKeyframe_ = false;        // chỉ dùng trên luồng nhận (trong submit)
    std::atomic<uint64_t> dropped_{0};

    std::thread thread_;               // khai báo CUỐI: tạo sau cùng, khi mọi thứ trên đã sẵn sàng
};

}  // namespace pipeline
