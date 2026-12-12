# Hiệu năng và luồng xử lý

Ghi lại những gì ảnh hưởng tới tốc độ của cam-manager trên Orange Pi 3B (RK3566): cách build,
các luồng của mỗi camera, những chỗ đã tối ưu và số đo thật. README chính: [README.md](README.md).

---

## 1. Build Release thay vì Debug

Cùng một mã nguồn, chỉ khác cách g++ dịch sang mã máy:

| | Debug | Release |
|---|---|---|
| Cờ biên dịch | `-g` (không tối ưu, như `-O0`) | `-O3 -DNDEBUG` |
| Phần chạy trên CPU | chậm, thường 3-10 lần | nhanh |
| Dùng khi | dò lỗi bằng `gdb` (từng dòng, xem biến) | chạy hằng ngày |
| `assert()` | có kiểm tra | bỏ qua |

**Phần cứng riêng không đổi tốc độ**: NPU (model), MPP (giải mã / mã hóa), RGA (thu nhỏ ảnh).
**Phần CPU nhanh lên**: giải output YOLO, NMS, vẽ khung / chữ / vùng, copy dữ liệu, kiểm tra vùng, ghép JSON.

### Chuyển sang Release

`CMakeLists.txt` mặc định Release khi chưa chọn. Nhưng nếu `build/` từng được tạo bằng
`-DCMAKE_BUILD_TYPE=Debug` thì CMake **nhớ** lựa chọn đó trong `build/CMakeCache.txt`. Xem đang là gì:

```bash
grep CMAKE_BUILD_TYPE: build/CMakeCache.txt
```

Đổi sang Release (build lại vài phút), rồi Ctrl+C + `./start.sh` để chạy bản mới:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
```

Cần dò lỗi thì build Debug ở thư mục riêng, bản chạy hằng ngày vẫn là Release:

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug && cmake --build build-debug
```

### Số đo (1 camera `cam_1`, YOLOv5s 640, NPU tự động 600 MHz, thẻ Hệ thống)

| | Debug | Release |
|---|---|---|
| Mỗi lần nhận diện | 61.2 ms | 60.4 ms |
| Lần nhận diện / giây | 16 | 17 |
| CPU (4 nhân) | 19 % ở 1800 MHz | 12 % ở 600 MHz |

CPU nhẹ hẳn (giảm tải nên tự hạ xung). Thời gian nhận diện gần như không đổi: gần hết 60 ms là
**NPU chạy model**, Release không làm nhanh được. Muốn nhanh hơn xem mục 4.

---

## 2. Các luồng của mỗi camera

```
luồng nhận (GStreamer)                luồng giải mã                     luồng NPU
appsink ─khung nén (move)─► hàng đợi 8 ─► MPP ─► NV12 ─┬─RGA─► 3 buffer ─► model ─► kết quả
                            (không chặn)               │       (ảnh mới nhất)
                                                       │
                                                       └─RGA─► 3 slot ─► luồng mã hóa: vẽ ─► MPP H.264 ─► luồng phát RTSP
                                                         (~2-3 ms)       (~11-15 ms / khung)
```

| Luồng | Việc | Đồng bộ với luồng khác |
|---|---|---|
| Nhận | lấy khung nén từ GStreamer | `BoundedQueue` 8 khung, `tryPush` không bao giờ chặn |
| Giải mã | MPP giải mã, RGA ảnh vào model, RGA ảnh phát lại, preview | 3 buffer cho NPU, 3 slot cho mã hóa (mutex + condition_variable) |
| NPU | chạy model, giải output, kiểm tra vùng, ghi sự kiện | lấy ảnh **mới nhất**, kết quả qua `detMu_` |
| Mã hóa | vẽ khung / vùng / chữ, MPP mã hóa H.264 | tối đa 2 ảnh chờ, cũ trước mới sau |
| Phát | đẩy gói H.264 lên mediamtx | `BoundedQueue`, đầy thì chờ khung IDR |

Không dùng semaphore: chỗ nào chờ đều là "chờ có việc", `mutex` + `condition_variable` là đủ
(semaphore của C++20 cũng chỉ làm y như vậy). Bộ đếm thống kê là `std::atomic`.

---

## 3. Những chỗ đã tối ưu

### 3.1 Mã hóa phát lại chạy luồng riêng (`pipeline/stream_output.*`)

**Trước:** luồng giải mã, sau mỗi khung, tự RGA ra 720p, vẽ, rồi **chờ** MPP mã hóa xong (~15-20 ms).
Camera 2K@25 fps chỉ có 40 ms / khung, còn phải trừ giải mã. 2 camera dùng chung bộ mã hóa →
luồng giải mã không kịp → hàng đợi đầy → bỏ khung tới khung I → **hình đứng** (nghi là lý do cam_2 đứng).

**Giờ:** luồng giải mã chỉ RGA chép ảnh vào 1 trong 3 slot (~2-3 ms) rồi đi tiếp. Luồng mã hóa riêng
vẽ + mã hóa. Bộ mã hóa chậm thì chỉ mất khung **phát lại** (đếm ở `thay=`), giải mã và nhận diện
không ảnh hưởng. 2 chỗ chờ để đỡ khung tới theo cụm (mạng hay đưa 2-3 khung cách nhau 1 ms).

**Kèm theo: chỉ mã hóa đúng `stream.fps`.** Trước đây camera ra bao nhiêu khung là mã hóa bấy nhiêu
(`cam_1` cài phát 15 fps nhưng thẻ Trực tiếp báo `out 30 fps`). Giờ khung quá fps bị bỏ ngay,
không tốn RGA lẫn mã hóa: camera 30 fps phát 15 fps bớt một nửa việc mã hóa. Cho phép khung tới
sớm nửa khoảng, nên camera lệch vài ms vẫn đủ fps.

Thử: chương trình thử đọc luồng `cam_1` (720p H.264 30 fps) từ mediamtx, phát lại lên `zt_out`:

| `stream.fps` | out thật | ms / khung | `thay` | giải mã | `drop` |
|---|---|---|---|---|---|
| 30 | 29-30 fps | 13-15 | 0 | 30 fps | 0 |
| 15 | 14-16 fps | 11-12 | 0 | 31 fps | 0 |
| 10 | 9-11 fps | 10-12 | 0 | 31 fps | 0 |

Luồng ra đọc lại bằng GStreamer: H.264 1280x720, 15 fps, có IDR + SPS. Tắt chương trình (Ctrl+C) dừng sạch.
**Chưa thử:** 2 camera 2K@25 cùng lúc (trường hợp cam_2 đứng) - cần camera thật.

### 3.2 Log không khoá chung (`camera/log.hpp`)

**Trước:** `logLine()` khoá một mutex chung, in bằng `std::endl` (ép ghi ra terminal ngay), rồi mới
gửi web / lưu sự kiện, vẫn trong khoá. Terminal chậm hoặc bị tạm dừng (SSH, MobaXterm, lỡ bấm
Ctrl+S) → **mọi luồng gọi log đứng chờ**, kể cả luồng NPU lúc ghi "phát hiện".

**Giờ:** mỗi dòng ghi bằng **một lệnh `write()`**, không khoá. Các dòng không lẫn chữ vào nhau;
terminal chậm thì chỉ luồng đang in chờ. Gửi web / lưu sự kiện tự khoá bên trong (`EventLog`, `EventStore`).
Thử: 8 luồng × 2000 dòng cùng lúc → 16000 / 16000 dòng nguyên vẹn.

### 3.3 Bớt một lần copy khung nén (`camera/rtsp_source.*`, `pipeline/decode_worker.*`)

**Trước:** khung từ GStreamer copy vào `vector`, rồi `DecodeWorker::submit()` copy thêm lần nữa.
**Giờ:** callback nhận `EncodedFrame&&`, khung được **chuyển** (move) thẳng vào hàng đợi. Bớt ~3-10 MB/giây
copy với 2 camera 2K.

---

## 4. Muốn nhận diện nhanh hơn

Với 1 camera, NPU đã bận ~100 % (17 lần/giây × 60 ms). 2 camera chia nhau NPU. Các cách:

| Cách | Ước tính | Đổi lại |
|---|---|---|
| Xung NPU 900 MHz (thẻ Cài đặt) | ~53 ms, −11 % (đã đo) | chip nóng hơn ~2 °C |
| Model đầu vào 416 thay 640 | ~−55 % (ước tính) | vật nhỏ / xa khó bắt hơn |
| YOLOv5n (nano) thay v5s | ~−60-70 % (ước tính) | kém chính xác hơn chút |
| Không nhận diện mọi khung (vd 5 lần/giây mỗi camera) | NPU dư nhiều | báo trễ hơn ~0.2 giây |

---

## 5. Đọc số đo

Mỗi giây terminal in (và thẻ Trực tiếp hiện) cho từng camera:

| Số | Nghĩa | Bình thường |
|---|---|---|
| `dec` | khung giải mã / giây = fps thật của camera | bằng fps camera |
| `q` | số khung nhiều nhất chờ giải mã | 0-3 |
| `drop` | khung nén bị bỏ vì giải mã không kịp | **0** (khác 0 = hình sẽ khựng) |
| `npu … fps … ms` | lần nhận diện / giây, ms mỗi lần (NPU + giải output) | |
| `skip` | ảnh vào NPU bị ảnh mới thay (NPU chậm hơn camera) | lớn là bình thường |
| `out … fps … ms` | khung phát lại / giây, ms mỗi khung (RGA + vẽ + mã hóa) | bằng `stream.fps` |
| `thay` | ảnh chờ phát bị bỏ vì bộ mã hóa không kịp | 0, thỉnh thoảng vài khung |

Khi thử 2 camera 2K@25, xem `drop` và `q` của từng camera: `drop` = 0 và `q` ≤ 3 là luồng giải mã theo kịp.
