#pragma once

// =============================================================================
// event_store.hpp - Lưu sự kiện ra file theo ngày, tự dọn theo số ngày / dung lượng
//
//   luồng NPU (phát hiện) ─┐
//   log (dòng lỗi)  ───────┴─► hàng đợi ──► luồng ghi ──► <thư mục>/YYYY-MM-DD.jsonl
//
// Mỗi dòng 1 JSON:
//   {"t":"14:32:05","cam":"cam_1","type":"hit","label":"person","score":82}
//   {"t":"14:40:11","cam":"cam_2","type":"error","text":"mất kết nối ..."}
//
// Ghi ở luồng riêng: ổ chậm / treo không làm chậm luồng NPU.
// Thư mục mặc định (events/ của chương trình) tự tạo. Thư mục trên ổ khác phải có sẵn
// (tạo lúc chọn ổ trên web): ổ bị rút → thư mục mất → ngừng ghi và báo lỗi, không
// ghi nhầm vào thư mục trống trên ổ hệ thống (dễ làm đầy máy mà không ai biết).
// =============================================================================

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "camera/camera_config.hpp"

namespace app {

// Một ổ đang gắn mà web cho chọn để lưu sự kiện
struct StorageMount {
    std::string mount, dev, kind;   // kind: "bộ nhớ trong / thẻ nhớ", "USB / SATA", "NVMe"
    std::string dir;                // thư mục lưu nếu chọn ổ này
    double totalGb = 0, freeGb = 0;
};
std::vector<StorageMount> storageMounts(const std::string& defaultDir);

class EventStore {
public:
    // cfg có ngay từ đầu: lần dọn đầu tiên đã dùng đúng giới hạn của người dùng
    EventStore(std::string defaultDir, const camera::EventsConfig& cfg);
    ~EventStore();   // ghi nốt hàng đợi rồi dừng luồng

    EventStore(const EventStore&) = delete;
    EventStore& operator=(const EventStore&) = delete;

    void configure(const camera::EventsConfig& c);   // đổi thư mục / giới hạn (dọn lại ngay)
    void detection(const std::string& cam, const std::string& label, float score);
    void zone(const std::string& cam, const std::string& zone, const std::string& label, float score);
    void error(const std::string& msg);              // dòng log lỗi, dạng "[cam] ..."

    const std::string& defaultDir() const { return defaultDir_; }
    std::string statusJson() const;                  // thư mục, dung lượng đã dùng, giới hạn, lỗi
    std::string daysJson() const;                    // ["2026-12-09", ...] mới nhất trước
    std::string dayJson(const std::string& date) const;   // mảng sự kiện 1 ngày ("[]" nếu không có)

private:
    struct Item { std::string date, line; };

    void push(Item it);
    void run();
    std::string dirLocked() const;   // cfg_.dir rỗng = defaultDir_

    const std::string defaultDir_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    camera::EventsConfig cfg_;
    bool cleanNow_ = true, stop_ = false;
    std::string error_;              // lỗi hiện tại ("" = đang ghi bình thường)
    uint64_t dropped_ = 0;           // số sự kiện không ghi được
    uint64_t used_ = 0;              // byte các file sự kiện (chỉ luồng ghi dùng)

    std::thread thread_;             // khai báo cuối: chạy sau khi mọi thành viên đã sẵn sàng
};

}  // namespace app
