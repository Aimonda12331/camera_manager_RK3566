# cam-manager

Chương trình C++ quản lý camera cho hệ thống camera AI trên **Orange Pi 3B (Rockchip RK3566)**.
Đọc luồng video từ camera IP (RTSP), giải mã bằng MPP, resize bằng RGA, nhận diện vật thể bằng NPU
(YOLOv5s, dễ thêm model khác), vẽ khung + nhãn, mã hóa H.264 bằng MPP và phát lại qua RTSP/WebRTC (mediamtx).

| | |
|---|---|
| Phần cứng | Orange Pi 3B, RK3566 (4× Cortex-A55, NPU 0.8 TOPS), RAM 4 GB |
| Hệ điều hành | Debian 12 (bookworm), kernel 5.10.160-rockchip-rk356x |
| Ngôn ngữ | C++17, CMake |
| Thư viện | GStreamer 1.22 (`gstreamer-1.0`, `gstreamer-app-1.0`), yaml-cpp 0.7, Rockchip MPP 1.3.10, librga 1.10.6 và librknnrt 2.5.0 (`~/rockchip/prefix`) |
| Camera đã thử | Tapo C222 (RTSP, H.265 2560×1440 @ 15 fps, có luồng audio PCMA), Logitech C310 (USB, MJPEG) |

---

> Hiệu năng, Debug / Release, các luồng và những chỗ đã tối ưu: xem [README_HIEU_NANG.md](README_HIEU_NANG.md).

## Trạng thái hiện tại

**Đã xong:** đọc config YAML (có kiểm tra lỗi), nguồn RTSP tự kết nối lại,
**giải mã H.265 bằng phần cứng MPP** ra ảnh NV12 trong dma-buf,
**resize + đổi màu bằng RGA** (zero-copy từ fd của MPP), và **nhận diện vật thể bằng NPU**:
- Ảnh vào model (YOLOv5s: RGB 640×640 letterbox) → NPU → danh sách vật thể theo tọa độ ảnh gốc.
- BGRX 640×360 → cửa sổ X11 (debug), có vẽ khung các vật thể tìm được.
- **Phát lại**: NV12 1280×720 → vẽ khung + nhãn → H.264 (MPP) → mediamtx → xem bằng VLC hoặc trình duyệt, **đủ 15 fps**.

Mỗi camera chạy 3 luồng xử lý: luồng nhận (RTSP) → luồng giải mã (MPP + RGA + preview + mã hóa)
→ luồng NPU (luôn lấy ảnh mới nhất), và thêm 1 luồng gửi RTSP. Luồng sau chậm không chặn được luồng trước.

Camera Tapo 2560×1440 chạy đủ **15 fps**, NPU nhận diện **15 fps** (YOLOv5s khoảng 55 ms/lần), phát lại
**15 fps** 1280×720 khoảng 2 Mbit/s. Cả chương trình dùng khoảng **25% của một nhân CPU**. Nhấn Ctrl+C thì thoát sạch.

```
[mpp] decoder h265 sẵn sàng
rga_api version 1.10.6_[3]
[tapo_c222] kết nối rtsp://admin:***@192.168.1.100:554/stream1
[tapo_c222] đã nối pad video/H265
[mpp] info change: 2560x1440  stride 2752x1440  buf 6966 KB
[rga] letterbox 2560x1440 → 640x360 tại (0,140) trong 640x640
[tapo_c222] khung đầu tiên: 2560x1440 NV12 fd=27  RGA yolo 9.95 ms, preview 7.09 ms
[tapo_c222] online pkt=27  dec=15 fps  rga=14.5 ms  q=2 drop=0  1277 kbit/s  key=0  reconnect=0
[tapo_c222]   npu=15 fps  58.8 ms  skip=0  thấy: chair:1 laptop:1 tv:1
[tapo_c222]   out=15 fps  14.2 ms  2158 kbit/s  đang phát rtsp://127.0.0.1:8554/tapo_c222
```

- `pkt`: số gói nén nhận được mỗi giây. Tapo gửi thêm các gói chỉ chứa SEI, nên con số này lớn hơn fps.
- `dec`: số khung giải mã ra ảnh mỗi giây, đây là **fps thật**.
- `rga`: thời gian RGA trung bình mỗi khung, tính cả 2 lần resize (preview + ảnh vào model).
- `q`: số khung nhiều nhất đang chờ trong hàng đợi giải mã trong giây vừa qua. 0–3 là theo kịp, 8 là đầy.
- `drop`: số khung bị bỏ vì luồng giải mã không theo kịp. Bình thường phải là 0.
- `npu`: số lần nhận diện mỗi giây, kèm thời gian trung bình mỗi lần (NPU + hậu xử lý).
- `skip`: số ảnh bị thay bằng ảnh mới hơn trước khi NPU kịp lấy (NPU chậm hơn camera). Không ảnh hưởng giải mã.
- `thấy`: các vật thể của lần nhận diện gần nhất, `-` là không thấy gì.
- `out`: số khung phát lại mỗi giây, thời gian mỗi khung (RGA + vẽ + mã hóa), bitrate thật, trạng thái kết nối server.

**Xem trực tiếp:** `CAM_PREVIEW=1` mở cửa sổ 640×360 cho mỗi camera qua X11 (MobaXterm).
Đã xem được hình Tapo thật trên Windows. Xem mục [Chạy](#3-chạy).

### Tiến trình

**Đang ở:** xong bước 13 (vẽ khung, mã hóa H.264, phát RTSP/WebRTC). Bước tiếp theo: 14 (camera USB).
Giao diện web quản lý (bước A–F) làm trên nhánh `web-ui`, mốc quay về: tag `v1.0-truoc-web`
(xem mục "Giao diện web").

| Bước | Nội dung | Kết quả | Commit |
|---|---|---|---|
| 1–7 | Khung dự án, config YAML, nguồn RTSP tự kết nối lại | Tự nối lại khi camera rớt, Ctrl+C thoát sạch | `7112419` |
| 8 | Giải mã phần cứng MPP (`decode/`) | 2560×1440 đủ 15 fps, khoảng 14% của 1 nhân CPU | `e0befa3` |
| 9 | Resize + đổi màu bằng RGA (`image/`) | Ảnh YOLO 640×640 + preview 640×360, khoảng 15 ms/khung | `c60193f` |
| 10 | Xem trực tiếp qua X11 (`display/`) | Đã xem hình Tapo thật trên Windows (khoảng 5 fps qua Tailscale) | `eec6f6e` |
| 11 | Luồng giải mã riêng, hàng đợi không chặn (`pipeline/`) | 15 fps, `drop=0`; xử lý chậm không chặn luồng nhận | `b1e36d9` |
| 12 | Nhận diện trên NPU (`detect/`), dễ thêm model khác | YOLOv5s 15 fps, 55 ms/lần; ảnh mẫu ra đúng 4 người + 1 xe buýt | `831d4b2` |
| 13 | Vẽ khung + nhãn, mã hóa H.264 (MPP), phát qua mediamtx (`encode/`) | Phát 1280×720 đủ 15 fps, ~2 Mbit/s, tự nối lại khi server tắt/bật | `9873886` |
| A | Tách `CameraPipeline` khỏi `main` (nhánh `web-ui`) | Log y hệt trước: 25 fps, NPU 16, `drop=0`, Ctrl+C thoát gọn | `45bf220` |
| B | `CameraManager` + HTTP server, API, log trực tiếp (SSE) | `/api/state` đúng số đo, không lộ mật khẩu | `7e6f1c2` |
| C–F | Giao diện web: video, log, sửa camera, tải model | Bật/tắt/sửa ô 2 không ảnh hưởng ô 1; model hỏng bị từ chối | `1c1740c` |

Đường đi của dữ liệu hiện tại (mỗi camera):

```
 luồng nhận                  luồng giải mã                                    luồng NPU
 ──────────                  ──────────────────────────────────────          ───────────────────────────
 Tapo (RTSP) → GStreamer ──► hàng đợi ──► MPP giải mã ──► RGA ─┬─► ảnh vào model ──► ô mới nhất ──► Detector
                             8 khung      NV12 dma-buf         │   (3 buffer quay vòng)            │ (YOLOv5s...)
                                                               ├─► BGRX 640×360 ─► cửa sổ X11 ◄────┤ khung
                                                               │                                    │
                                                               └─► NV12 1280×720 ─► vẽ khung+nhãn ◄─┘
                                                                     ─► MPP H.264 ─► luồng gửi ─► mediamtx ─► VLC / trình duyệt
```

### Kế hoạch tiếp theo

| Thứ tự | Việc | Ghi chú |
|---|---|---|
| **14** | **Camera USB (C310)**: `UsbSource` + giải mã MJPEG bằng MPP | Đã tạm để sau |
| 15 | Việc phụ: `frame_stats`, `config/cameras.example.yaml`, bỏ độ trễ 1 khung của MPP, chạy cam_manager + mediamtx bằng systemd | |

### Thiết kế nhận diện (module `detect/`, đã làm ở bước 12)

Mục tiêu: chạy YOLOv5s trước, nhưng **chừa chỗ để thêm model khác** (YOLOv8, SSD, model tự huấn luyện...)
mà không phải sửa `main`, luồng NPU hay phần RGA. Cách thêm model: xem [mục này](#thêm-một-loại-model-mới).

Có sẵn trên board:

| Thứ | Đường dẫn |
|---|---|
| Runtime | `librknnrt` 2.5.0 (`~/rockchip/prefix/lib/rknn`), header `rknn_api.h` |
| YOLOv5s | `/opt/rknn_yolov5_demo/model/RK356X/yolov5s-640-640.rknn` + `coco_80_labels_list.txt` |
| MobileNet-SSD | `/usr/share/rknn_demo/mobilenet_ssd.rknn` (file cũ 32 MB, có thể là định dạng RKNN đời cũ, chưa thử) |

Chia làm 3 lớp, chỉ lớp giữa phụ thuộc vào loại model:

```
 ┌───────────────────────────────────────────────────────────────────────────────┐
 │ DetectWorker (pipeline/)  luồng NPU, lấy khung mới nhất, không biết loại model │
 └──────────────────────────────────┬────────────────────────────────────────────┘
                                    │ Detector* (giao diện chung)
 ┌──────────────────────────────────▼────────────────────────────────────────────┐
 │ Detector (detect/)   Yolov5Detector │ (sau) Yolov8Detector │ (sau) SsdDetector │
 │                      mỗi model chỉ viết phần giải output thành danh sách khung │
 └──────────────────────────────────┬────────────────────────────────────────────┘
                                    │ dùng chung
 ┌──────────────────────────────────▼────────────────────────────────────────────┐
 │ RknnModel (detect/)  bọc librknnrt: nạp file .rknn, hỏi kích thước vào/ra,     │
 │                      nhận ảnh qua dma-buf fd (zero-copy), chạy, trả output     │
 │ postprocess          NMS, đổi tọa độ letterbox → ảnh gốc, đọc file nhãn        │
 └───────────────────────────────────────────────────────────────────────────────┘
```

Các thành phần:

- **`Detection`**: `{x1, y1, x2, y2, score, classId, label}`, tọa độ **theo ảnh gốc** (2560×1440),
  model nào cũng trả về cùng dạng này.
- **`Detector`** (lớp ảo): mọi model đều có
  - `InputSpec input()`: model cần ảnh vào kích thước nào, định dạng màu nào (RGB/BGR), letterbox hay kéo giãn.
    `main` tạo `RgaResizer` **theo `InputSpec`** thay vì ghi cứng 640×640, nên model 320×320 hay 416×416 cũng chạy được.
  - `detect(ảnh, thông tin letterbox) → vector<Detection>`.
- **`RknnModel`**: code chung cho mọi model `.rknn`. Đọc kích thước vào/ra từ chính file model (`rknn_query`),
  nên không ghi cứng số liệu nào.
- **`createDetector(cfg)`** (factory): bảng `"yolov5" → Yolov5Detector`. Thêm model mới chỉ cần:
  1. Viết 1 file `xxx_detector.cpp` (lớp con của `Detector`, chỉ phần giải output).
  2. Thêm 1 dòng đăng ký `"xxx"` vào factory.
  3. Thêm model qua web (thẻ Cài đặt) hoặc khai báo trong `models/models.yaml`.
- **`DetectWorker`**: luồng NPU riêng. Luồng giải mã đặt ảnh vào **ô chứa khung mới nhất** (ghi đè ảnh cũ);
  NPU chậm thì chỉ bỏ ảnh đã giải mã, không mất GOP.

Cấu hình: khai báo model một lần trong `models/models.yaml`, camera (trong `cameras.yaml`) chọn model
theo tên. Không có `model` thì camera đó không nhận diện. Xem mục "Thư mục model" bên dưới.

Lưu ý: RK3566 chỉ có **1 nhân NPU**. Nhiều camera dùng chung 1 model thì tạo context bằng
`rknn_dup_context` (dùng chung trọng số, không nạp lại file). Tổng fps NPU (khoảng 18 fps với YOLOv5s) chia cho các camera.

---

## Cấu trúc thư mục

```
cam-manager/
├── CMakeLists.txt              # thư viện camera, decode, image, display, encode, detect, pipeline + cam_manager
├── setup.sh                    # cài đủ từ máy mới: apt, MPP, RGA, RKNN, mediamtx, model mẫu, build
├── start.sh                    # chạy mediamtx + cam_manager
├── README_HIEU_NANG.md         # hiệu năng: Debug / Release, các luồng, tối ưu, số đo
├── setup_npu_freq.sh           # (tuỳ chọn) cho đổi xung nhịp NPU trên web
├── config/
│   ├── cameras.example.yaml    # file mẫu (mật khẩu giả), setup.sh chép thành cameras.yaml
│   └── cameras.yaml            # danh sách camera (CHỨA MẬT KHẨU, đã .gitignore)
├── include/camera/
│   ├── camera_config.hpp       # CameraConfig, ModelConfig, AppConfig, loadAppConfig()
│   ├── encoded_frame.hpp       # struct EncodedFrame (1 khung H.264/H.265 đã nén)
│   ├── rtsp_source.hpp         # class RtspSource
│   └── log.hpp                 # logLine(): in log an toàn khi nhiều luồng
├── include/decode/
│   └── mpp_decoder.hpp         # class MppDecoder, struct DecodedFrame (NV12), writeNv12()
├── include/image/
│   ├── dma_buffer.hpp          # class DmaBuffer: cấp phát dma-buf từ /dev/dma_heap
│   ├── rga_resizer.hpp         # class RgaResizer, ImageView, PixelFormat, Fit (Stretch/Letterbox)
│   └── nv12_painter.hpp        # class Nv12Painter: vẽ khung, nền, chữ 5x7 lên NV12
├── include/encode/
│   ├── mpp_encoder.hpp         # class MppEncoder: H.264 bằng MPP, nhận dma-buf fd
│   └── rtsp_publisher.hpp      # class RtspPublisher: luồng riêng đẩy lên mediamtx, tự nối lại
├── include/detect/
│   ├── detector.hpp            # GIAO DIỆN CHUNG: Detector, Detection, InputSpec, createDetector()
│   ├── rknn_model.hpp          # class RknnModel: bọc librknnrt (dùng chung cho mọi model)
│   └── postprocess.hpp         # nms(), loadLabels(), clampToImage()
├── include/display/
│   └── x11_preview.hpp         # class X11Preview: cửa sổ xem trước qua X11
├── include/pipeline/
│   ├── bounded_queue.hpp       # BoundedQueue<T>: hàng đợi giới hạn, tryPush không chặn
│   ├── decode_worker.hpp       # class DecodeWorker: hàng đợi + luồng giải mã MPP
│   ├── detect_worker.hpp       # class DetectWorker: luồng NPU, 3 buffer, lấy ảnh mới nhất
│   └── stream_output.hpp       # class StreamOutput: RGA → (luồng mã hóa riêng) vẽ → mã hóa → phát
├── src/
│   ├── main.cpp                # đọc config → nạp model → mỗi camera 3 luồng → in thống kê
│   ├── camera/
│   │   ├── camera_config.cpp   # đọc + kiểm tra YAML
│   │   └── rtsp_source.cpp     # pipeline GStreamer, watchdog, kết nối lại
│   ├── decode/
│   │   └── mpp_decoder.cpp     # giải mã H.264/H.265 bằng MPP (không phụ thuộc GStreamer)
│   ├── image/
│   │   ├── dma_buffer.cpp      # DMA_HEAP_IOCTL_ALLOC, mmap, đồng bộ cache
│   │   ├── rga_resizer.cpp     # resize + đổi màu bằng RGA (im2d), letterbox
│   │   └── nv12_painter.cpp    # vẽ lên mặt Y/UV, font 5x7 viết sẵn
│   ├── encode/
│   │   ├── mpp_encoder.cpp     # cấu hình CBR, GOP, SPS/PPS mỗi IDR, import dma-buf
│   │   └── rtsp_publisher.cpp  # appsrc → h264parse → rtspclientsink, thử lại mỗi 3 s
│   ├── detect/
│   │   ├── rknn_model.cpp      # nạp .rknn, hỏi kích thước vào/ra, input dma-buf zero-copy
│   │   ├── postprocess.cpp     # NMS, nhãn
│   │   ├── detector_factory.cpp# BẢNG "loại model" → hàm tạo (thêm model: thêm 1 dòng)
│   │   ├── detectors.hpp       # khai báo makeYolov5()... (nội bộ)
│   │   └── yolov5_detector.cpp # YOLOv5: chỉ phần giải output (mẫu để viết model khác)
│   ├── display/
│   │   └── x11_preview.cpp     # appsrc → videoconvert → ximagesink, vẽ khung, bỏ khung khi chậm
│   └── pipeline/
│       ├── decode_worker.cpp   # submit() / run(), bỏ khung tới khung I khi đầy
│       ├── detect_worker.cpp   # chọn buffer trống, ô mới nhất, luồng NPU
│       └── stream_output.cpp   # đổi tọa độ, vẽ nhãn "PERSON 82%", đếm thống kê
└── .vscode/c_cpp_properties.json   # trỏ IntelliSense tới build/compile_commands.json
```

---

## Cài đặt và build

### 1. Cài đủ từ máy mới (một lần)

Trên Orange Pi 3B (RK3566, Debian 12), clone về thư mục nào cũng được:

```bash
git clone https://github.com/Aimonda12331/camera_manager_RK3566.git && cd camera_manager_RK3566 && ./setup.sh
```

`setup.sh` chạy bằng user thường (tự hỏi mật khẩu sudo khi cần). Bước nào đã xong thì bỏ qua, chạy lại không sao:

| Bước | Việc | Ở đâu |
|---|---|---|
| 1 | Gói apt: build-essential, cmake, ninja, git, curl, yaml-cpp, libdrm, GStreamer (base, good, bad, rtsp, x) | hệ thống (sudo) |
| 2 | Thêm user vào nhóm `video`, `render` (RGA, dma-buf, NPU) - **đăng nhập lại** sau bước này | hệ thống (sudo) |
| 3 | MPP: build từ mã nguồn `rockchip-linux/mpp`, ghim commit `9b56348` | `~/rockchip/prefix` |
| 4 | librga 1.10.6: thư viện dựng sẵn `airockchip/librga`, ghim commit `2b32edc`, kiểm tra sha256 | `~/rockchip/prefix` |
| 5 | librknnrt 2.5.0 + `rknn_api.h` từ `airockchip/rknn-toolkit2`, kiểm tra sha256 | `~/rockchip/prefix` |
| 6 | mediamtx 1.22.1, kiểm tra sha256; tắt RTMP / HLS / SRT / MoQ (`mediamtx.yml` đã có thì giữ nguyên) | `~/rockchip/mediamtx` |
| 7 | Model mẫu YOLOv5s COCO: chép từ bản demo có sẵn trong ảnh hệ điều hành (`/opt/rknn_yolov5_demo`), không có thì bỏ qua | `models/` |
| 8 | `config/cameras.yaml` từ `cameras.example.yaml` (đã có thì không ghi đè), `chmod 600` | `config/` |
| 9 | Build `cam_manager` (Release; thư mục `build/` đã có thì giữ cấu hình cũ) | `build/` |

Sau đó sửa `url` / `username` / `password` trong `config/cameras.yaml` (hoặc trên web), rồi `./start.sh`.
Muốn đổi xung nhịp NPU trên web: chạy thêm `./setup_npu_freq.sh` một lần.

Nâng cấp một thành phần: đổi phiên bản + sha256 ở đầu `setup.sh`, xoá bản cũ trong `~/rockchip/prefix`, chạy lại.

### 2. Build lại sau khi sửa code

```bash
cmake --build build
```

Mặc định build ở chế độ `Release`, có bật `-Wall -Wextra`.

### 3. Chạy

```bash
./build/cam_manager                       # dùng config mặc định
./build/cam_manager /đường/dẫn/khác.yaml  # truyền file config qua đối số
```

Đường dẫn mặc định là **đường dẫn tuyệt đối**, do CMake ghi vào lúc build
(`DEFAULT_CONFIG_PATH` = `<thư mục dự án>/config/cameras.yaml`). Vì vậy đứng ở thư mục nào chạy cũng được.

Nhấn **Ctrl+C** để dừng. Mã thoát `0` là bình thường, `1` là config sai hoặc không có camera nào chạy được.

#### Xem video phát lại (có khung nhận diện), mượt 15 fps

1. Chạy mediamtx (RTSP server) trên board, để riêng 1 terminal:
   ```bash
   cd ~/rockchip/mediamtx && ./mediamtx mediamtx.yml
   ```
2. Chạy chương trình (camera trong config phải có mục `stream`):
   ```bash
   ~/cam-manager/build/cam_manager
   ```
   Log có dòng `[stream] đang phát rtsp://127.0.0.1:8554/tapo_c222`. Chạy chương trình trước mediamtx
   cũng được: chương trình tự thử nối lại mỗi 3 s.
3. Xem trên máy Windows (thay `<IP board>` bằng IP LAN hoặc IP Tailscale của board):
   - **VLC**: Media → Open Network Stream → `rtsp://<IP board>:8554/tapo_c222`
   - **Trình duyệt** (WebRTC, độ trễ thấp): `http://<IP board>:8889/tapo_c222`
   - ffplay: `ffplay -rtsp_transport tcp rtsp://<IP board>:8554/tapo_c222`

Video đã nén H.264 (~2 Mbit/s) nên mượt cả khi xem từ xa qua Tailscale, khác với X11 bên dưới.

#### Xem trực tiếp qua MobaXterm (X11, để debug)

Phải chạy trong **phiên SSH của MobaXterm** có bật **X11-Forwarding**. Biểu tượng X server ở góc trên bên phải
phải đang bật. Terminal của VS Code không có X11.

```bash
echo $DISPLAY        # phải ra dạng localhost:10.0
```

```bash
CAM_PREVIEW=1 ~/cam-manager/build/cam_manager
```

Mỗi camera mở một cửa sổ 640×360. Đó là ảnh RGA thu nhỏ từ khung MPP giải mã, đúng ảnh chương trình đang xử lý.

| Biến môi trường | Ý nghĩa |
|---|---|
| `CAM_PREVIEW=1` | Mở cửa sổ xem trước |
| `CAM_PREVIEW_SINK="..."` | Thay `ximagesink` bằng sink khác, ví dụ `"jpegenc ! multifilesink location=/tmp/p_%03d.jpg"` để thử khi không có X11 |
| `CAM_SNAPSHOT_DIR=/tmp` | Lưu khung đầu tiên (ảnh gốc NV12 và 2 ảnh RGA) ra file |

Lưu ý:
- Không thấy cửa sổ: xem ở **màn hình thứ hai** hoặc phía sau cửa sổ MobaXterm, tìm biểu tượng
  tên camera (ví dụ `tapo_c222`) trên taskbar của Windows.
- Hình X11 chỉ cập nhật khoảng **5 fps**, kể cả trong LAN: X11 qua SSH gửi ảnh **chưa nén**
  (0,9 MB/khung) qua kênh SSH mã hóa, MobaXterm không có XShm. Camera vẫn chạy 15 fps (`dec=15`).
  Muốn xem mượt thì dùng video phát lại ở trên.
- Không có `DISPLAY`, hoặc không mở được X, thì chỉ báo lỗi và **tắt preview**. Camera vẫn chạy tiếp.
- **Nếu phiên SSH bị đóng hẳn** khi đang xem, Xlib mất kết nối và sẽ thoát cả chương trình.
  Đây là hành vi mặc định của Xlib, không chặn được. Vì vậy chỉ bật preview khi debug.

---

## File cấu hình `config/cameras.yaml`

```yaml
stream_server: rtsp://127.0.0.1:8554   # RTSP server nhận luồng phát lại (mặc định như này)
# npu_mhz: 900                         # xung nhịp NPU cố định; bỏ dòng / 0 = tự động (xem "Xung nhịp NPU")
events:                                # lưu sự kiện (không bắt buộc, xem "Lưu sự kiện")
  # dir: /mnt/ssd/cam-manager-events   # bỏ dòng = events/ của chương trình (ổ hiện tại)
  keep_days: 30                        # xoá ngày cũ hơn
  max_mb: 2048                         # vượt thì xoá ngày cũ nhất

cameras:
  - name: tapo_c222
    type: rtsp                    # rtsp | usb (mặc định rtsp)
    url: rtsp://192.168.1.100:554/stream1
    username: admin
    password: "mật khẩu thật"     # ghi bình thường, kể cả @; code tự mã hóa vào URL
    # password_env: CAM1_PASS     # hoặc lấy từ biến môi trường
    codec: h265                   # h264 | h265
    latency_ms: 200               # 0..5000
    model: coco                   # tên model trong models/models.yaml, bỏ trống = không nhận diện
    stream:                       # phát lên <stream_server>/<tên camera> (bỏ mục này = không phát)
      width: 1280                 # 160..3840, số chẵn (khác tỉ lệ camera thì có viền đen)
      height: 720                 # 120..2160, số chẵn
      fps: 15                     # fps dự kiến, cho bộ điều khiển bitrate
      bitrate_kbps: 2000          # 100..20000
    zones:                        # vùng cảnh báo (không bắt buộc, xem "Vùng cảnh báo"); vẽ trên web tiện hơn
      - name: cong
        rule: touch               # touch | foot | center (mặc định foot)
        classes: [person]         # bỏ = mọi lớp
        points: [[0.1, 0.5], [0.5, 0.5], [0.5, 1], [0.1, 1]]   # 3..32 điểm, tọa độ 0..1 theo ảnh camera
        # enabled: false          # tắt vùng mà không xoá
    # zones_only: true            # chỉ nhận diện trong vùng
    enabled: true

  - name: usb_c310
    type: usb
    device: /dev/v4l/by-id/usb-046d_081b_XXXXXXXX-video-index0
    format: mjpeg                 # mjpeg | yuyv
    width: 1280                   # 160..3840
    height: 720                   # 120..2160
    fps: 30                       # 1..60
    enabled: true
```

**Không commit file có mật khẩu.** `config/cameras.yaml` đã có trong `.gitignore`.
Khi chia sẻ, hãy tạo một file mẫu `config/cameras.example.yaml` dùng mật khẩu giả.

### Các điều kiện được kiểm tra

| Loại | Ví dụ |
|---|---|
| Bắt buộc có | `name`; `url` khi `type: rtsp`; `device` khi `type: usb` |
| Đúng kiểu | `fps: abc` → lỗi |
| Trong khoảng | `fps: 120` → lỗi (1..60) |
| Trong danh sách cho phép | `type: ip` → lỗi (chỉ nhận rtsp, usb) |
| Hợp lệ | URL phải bắt đầu bằng `rtsp://` và không chứa `user:pass@` |
| Không trùng | Hai camera cùng `name`, hai model cùng `name`, hoặc hai camera USB cùng `device` |
| Tham chiếu | `model: coc` mà không có model `coc` trong `models/models.yaml` → lỗi |
| Lớp lọc | `classes` có tên không nằm trong file nhãn → lỗi khi nạp model; có `classes` mà thiếu `labels` → lỗi config |

Mỗi lỗi đều báo kèm **tên file, số thứ tự camera và số dòng**, ví dụ:

```
[config] config/cameras.yaml, camera #2, dòng 9: 'fps' = 120, phải trong khoảng 1..60
```

---

## Tiến trình từng bước

### Bước 1: Dựng khung dự án

- Tạo cấu trúc `include/camera/` và `src/camera/`, gom phần camera thành thư viện tĩnh `camera`.
  `main.cpp` chỉ việc link vào thư viện này.
- `CMakeLists.txt`: dùng C++17, tìm GStreamer qua `pkg-config` (`IMPORTED_TARGET`), tìm `yaml-cpp` và `Threads`.
- **Sửa lỗi gạch đỏ của VS Code** (`gst/gst.h` not found): header của GStreamer nằm trong thư mục con
  (`/usr/include/gstreamer-1.0`, `glib-2.0`...).
  - Bật `set(CMAKE_EXPORT_COMPILE_COMMANDS ON)` trong CMake.
  - Trỏ `.vscode/c_cpp_properties.json` → `"compileCommands": "${workspaceFolder}/build/compile_commands.json"`.
- Đã ghi nhận:
  - `target_include_directories` nhận **một thư mục**, không dùng `*` hay `/**`.
  - `#include` phải ghi từ gốc `include/`, ví dụ `"camera/camera_config.hpp"`.

### Bước 2: `log.hpp`

- `logLine(msg, error)` in ra `cout` hoặc `cerr`, có khóa `std::mutex` để log của nhiều luồng không lẫn vào nhau.

### Bước 3: Đọc và kiểm tra config YAML (`camera_config`)

- `CameraConfig` dùng chung một struct cho cả RTSP và USB, phân biệt bằng `SourceType`.
- Các hàm trợ giúp (nằm trong namespace ẩn danh):
  - `fail(node, msg)`: ném lỗi kèm số dòng, lấy từ `node.Mark().line + 1`.
  - `need<T>`: trường bắt buộc.
  - `opt<T>`: trường tùy chọn. Thiếu thì dùng giá trị mặc định, có mà **sai kiểu thì vẫn báo lỗi**.
  - `optRange`: kiểm tra khoảng giá trị.
  - `oneOf`: kiểm tra giá trị nằm trong danh sách cho phép.
- `fullUrl()`: chèn `user:pass@` vào URL, mã hóa ký tự đặc biệt (`@` → `%40`).
  `maskedUrl()`: giống `fullUrl()` nhưng thay mật khẩu bằng `***` để in log.
- Hỗ trợ `password_env`, để lấy mật khẩu từ biến môi trường.
- Đã thử 14 trường hợp, gồm file đúng, các loại file lỗi và file không tồn tại: **tất cả đều đúng**.

### Bước 4: `main.cpp` đọc config

- Lấy đường dẫn config từ đối số `argv[1]`. Không có đối số thì dùng `DEFAULT_CONFIG_PATH`.
- Sửa lỗi `không mở được file` khi chạy từ trong `build/`: lỗi do đường dẫn tương đối được tính
  theo thư mục đang đứng. Đã sửa bằng đường dẫn tuyệt đối mà CMake ghi vào lúc build:
  ```cmake
  target_compile_definitions(cam_manager PRIVATE
      DEFAULT_CONFIG_PATH="${CMAKE_CURRENT_SOURCE_DIR}/config/cameras.yaml")
  ```

### Bước 5: `rtsp_source` vòng 1, nhận khung qua appsink

- `EncodedFrame` gồm `data` (byte-stream có start code), `ptsNs` và `keyframe`.
- Pipeline:
  ```
  rtspsrc protocols=tcp ! rtph265depay ! h265parse config-interval=-1
          ! video/x-h265,stream-format=byte-stream,alignment=au
          ! appsink sync=false max-buffers=4 drop=true
  ```
  - `alignment=au`: mỗi buffer đúng bằng 1 khung.
  - `config-interval=-1`: chèn VPS/SPS/PPS trước mỗi khung I, để sau này MPP giải mã được ngay.
- Luồng riêng gọi `gst_app_sink_try_pull_sample(100 ms)`. Không dùng `pull_sample`, vì hàm đó
  chờ mãi khi mất kết nối và làm `stop()` bị treo.
- Bắt Ctrl+C: signal handler chỉ bật cờ `g_stop`, còn việc dừng thật sự làm ở `main`.
- `main` đếm số khung, số khung I và số byte bằng `std::atomic`, in fps và kbit/s mỗi giây.

### Bước 6: Chuyển từ `gst_parse_launch` sang GStreamer API

- Tạo từng element bằng `gst_element_factory_make` rồi `gst_bin_add` ngay. Pipeline sở hữu
  các element, nên chỉ cần unref pipeline.
- Đặt thuộc tính bằng `g_object_set`. Phải **đúng kiểu** (`guint`, `guint64`) và **kết thúc bằng `nullptr`**.
- `protocols=tcp` là kiểu flags, nên đặt bằng `gst_util_set_object_arg`.
- `rtspsrc` tạo pad động, nên nối trong signal **`pad-added`** (`onPadAdded`, hàm static, nhận `this` qua `gpointer`).
  Chỉ nối pad `media=video`, **bỏ qua audio**. Tapo có gửi kèm luồng PCMA.
- Lỗi đã gặp: quên thay đoạn `gst_parse_launch` trong `start()`, dẫn tới `pipelineDescription was not declared`.

### Bước 7: `rtsp_source` vòng 2, tự kết nối lại

- Toàn bộ vòng đời pipeline chuyển vào luồng `run()`:
  ```
  run():  buildPipeline → PLAYING → readLoop() → teardown() → chờ backoff → lặp lại
  ```
- **Watchdog 5 s**: rút dây mạng hay camera treo thường không sinh lỗi nào trên bus. Nếu quá 5 giây
  không nhận được khung thì coi như mất kết nối.
- **`tcp-timeout` = 5 s** (mặc định 20 s): phát hiện camera tắt nhanh hơn.
- **Backoff** 1 → 2 → 4 → 8 → 16 → 30 s. Đang chạy tốt mà bị rớt thì quay về chờ 1 s.
- `waitFor()` dùng `condition_variable`, nên Ctrl+C trong lúc đang chờ vẫn thoát ngay (khoảng 0,24 s).
- `stop()` đặt `running_ = false` trong khi giữ `mu_`, để tránh "lỡ thông báo".
- Thêm `connected()` (chỉ `true` khi đã nhận được khung thật) và `reconnects()`.
  `main` in thêm `online`/`OFFLINE` và số lần `reconnect`.
- Kết quả thử:

  | Tình huống | Kết quả |
  |---|---|
  | Nguồn phát tắt hẳn | EOS → thử lại 1, 2, 4, 8 s → nguồn phát chạy lại thì tự nối lại |
  | Nguồn im lặng, không báo lỗi | Watchdog phát hiện sau 5 s → kết nối lại |
  | Ctrl+C khi đang chờ | Thoát sau 0,24 s |
  | Tapo thật | 23–28 gói/s (fps thật là 15, xem bước 8), thoát sạch |

### Bước 8: Giải mã phần cứng bằng MPP (module `decode/`)

- Module riêng `decode/` (thư viện `decode`) chỉ phụ thuộc MPP, **không phụ thuộc GStreamer hay `camera/`**.
  Đầu vào là con trỏ dữ liệu nén, nên dùng được cho mọi nguồn.
- CMake tìm MPP qua `pkg-config` trong `~/rockchip/prefix`. Có thể đổi chỗ bằng `-DRK_PREFIX=...`.
  Đường dẫn thư viện được ghi vào RPATH, nên chạy **không cần** `source ~/rockchip/env.sh`.
- Trình tự MPP:
  ```
  mpp_create → SPLIT_MODE=0 (đầu vào đã là từng khung) → mpp_init(DEC, HEVC/AVC)
  mỗi khung: decode_put_packet → decode_get_frame
     ├─ info change (lần đầu / đổi độ phân giải): tạo buffer group DRM, giới hạn 24 buffer,
     │                                            gửi INFO_CHANGE_READY
     ├─ khung lỗi / discard: bỏ qua
     └─ khung tốt: DecodedFrame {width, height, horStride, verStride, fd (dma-buf), ptr, ptsNs}
  ```
- `DecodedFrame` **chỉ hợp lệ trong callback**. Sau đó buffer quay về pool của MPP.
  `fd` là dma-buf, sẽ đưa thẳng cho RGA mà không copy qua CPU.
- Tapo 2560×1440 có `horStride = 2752` (căn lề cho phần cứng), nên khi đọc ảnh phải nhảy theo stride, không theo width.
- **Bỏ gói không có ảnh:** Tapo gửi khoảng 12 gói/s chỉ chứa SEI. Đưa các gói này vào MPP sẽ làm nó in
  `h265d_decode_nal_sei ret -1004` liên tục. `hasVclNal()` quét loại NAL và bỏ qua gói không có slice.
- `put_packet` chờ tối đa 50 ms. Lỗi chỉ báo một lần cho mỗi đợt kẹt.
- Độ trễ hiện tại: put/get bất đồng bộ, nên ảnh thường ra trễ 1 khung. Sẽ tách sang luồng riêng khi ghép RGA/NPU.
- `main`: trong `Running`, `dec` khai báo **trước** `src`. Thành viên bị hủy theo thứ tự ngược,
  nên luồng của `src` dừng trước rồi mới hủy decoder.
- Lưu 1 khung để kiểm tra:
  ```bash
  CAM_SNAPSHOT_DIR=/tmp ./build/cam_manager
  ffmpeg -f rawvideo -pix_fmt nv12 -s 2560x1440 -i /tmp/tapo_c222_2560x1440.nv12 -vf scale=960:-1 /tmp/tapo.png
  ```
- Kết quả thử:

  | Tình huống | Kết quả |
  |---|---|
  | Tapo 2560×1440 H.265 | 15 fps, ảnh đúng màu, khoảng 14% của 1 nhân CPU, không còn log lỗi SEI |
  | Mất kết nối, nguồn quay lại với độ phân giải khác (640×360 → 1280×720) | Info change xử lý đúng, giải mã tiếp |
  | Luồng H.265 RGB/4:4:4 (profile Rext) | Phần cứng RK3566 **không hỗ trợ**. Chính `mpi_dec_test` của Rockchip cũng treo. Decoder báo lỗi một lần, không làm chậm nguồn |

### Bước 9: Resize và đổi màu bằng RGA (module `image/`)

- Module riêng `image/` (thư viện `image`) chỉ phụ thuộc librga, **không phụ thuộc MPP hay GStreamer**.
  Ảnh nguồn được mô tả bằng `ImageView {fd, width, height, wstride, hstride, format}`.
- **`DmaBuffer`**: cấp phát dma-buf bằng `DMA_HEAP_IOCTL_ALLOC` trên `/dev/dma_heap/system-dma32`, rồi `mmap`.
  - Dùng heap `dma32` vì **RGA2 trên RK3566 chỉ truy cập được địa chỉ dưới 4 GB**.
  - Bộ nhớ có cache, nên CPU đọc hoặc ghi phải bọc bằng `beginCpuAccess()` / `endCpuAccess()` (`DMA_BUF_IOCTL_SYNC`).
  - NPU sau này sẽ dùng lại `DmaBuffer` để nhận ảnh qua fd.
- **`RgaResizer`**: kích thước và định dạng đích cố định, bộ nhớ đích cấp phát và `importbuffer_fd` **một lần**.
  - Mỗi khung: import fd nguồn của MPP → `improcess(src, dst, srect, drect, IM_SYNC)`.
    RGA resize và đổi màu NV12 → RGB/BGRX **trong cùng một lượt**.
  - `Fit::Letterbox`: `scale = min(640/w, 640/h)`, ảnh nằm giữa, phần đệm màu xám 114.
    Phần đệm được tô bằng CPU **một lần** khi nguồn đổi kích thước, vì mỗi khung RGA chỉ ghi vào vùng ảnh.
    Có `rectX/Y/W/H()` và `srcWidth/Height()` để đổi tọa độ khung nhận diện về ảnh gốc.
  - Các giá trị rect đều làm tròn chẵn, vì YUV420 yêu cầu vậy. Stride đích căn lề 16 điểm ảnh.
- `main`: mỗi camera có `toYolo` (RGB888 640×640 letterbox) và `toPreview` (BGRX8888 640×360 stretch).
  Cả hai đều khai báo trước `src`, để luồng của `src` dừng trước rồi mới hủy chúng. In thêm `rga=` ms/khung.
  `CAM_SNAPSHOT_DIR` lưu thêm `*_yolo_640x640.rgb` và `*_preview_640x360.bgrx`. Xem bằng:
  ```bash
  ffmpeg -f rawvideo -pix_fmt rgb24 -s 640x640 -i /tmp/tapo_c222_yolo_640x640.rgb /tmp/yolo.png
  ffmpeg -f rawvideo -pix_fmt bgr0  -s 640x360 -i /tmp/tapo_c222_preview_640x360.bgrx /tmp/preview.png
  ```
- Kết quả thử:

  | Tình huống | Kết quả |
  |---|---|
  | Tapo 2560×1440 → YOLO + preview | Khoảng 15 ms/khung cho cả hai (khoảng 7,5 ms mỗi ảnh), vẫn 15 fps, CPU 11% của 1 nhân. Ảnh đúng màu, letterbox đúng (`padY=140`) |
  | Nguồn đổi 640×360 → 1280×720 | Letterbox tính lại tự động, không lỗi. RGA 2,6 ms → 7 ms |

  Thời gian RGA tăng theo kích thước **ảnh nguồn**, vì RGA2 phải đọc hết ảnh gốc.

### Bước 10: Xem trực tiếp qua X11 (module `display/`)

- `X11Preview` dựng pipeline: `appsrc ! queue leaky=downstream ! videoconvert ! ximagesink sync=false handle-events=false`.
  - `handle-events=false` là bắt buộc với MobaXterm, vì X server của nó không hỗ trợ XInput2.
  - `appsrc max-buffers=2 leaky-type=downstream` và `queue leaky`: X11 qua SSH chậm thì **bỏ khung cũ**,
    `push()` không bao giờ chặn luồng camera.
  - Tên cửa sổ là tên camera, gửi qua tag `title`.
- Ảnh hiển thị là `toPreview` (BGRX 640×360 từ RGA). Ảnh được copy sang GstBuffer bằng CPU
  (khoảng 0,9 MB/khung), sau khi `beginCpuAccess()` để đồng bộ cache của dma-buf.
- Lý do dùng 640×360: X11 qua SSH gửi ảnh **chưa nén**. 640×360×4×15 fps ≈ 14 MB/s, còn 2560×1440 thì không thể.
- Lỗi hiển thị (không mở được X, đóng cửa sổ) chỉ tắt preview của camera đó, chương trình chạy tiếp.
- Kết quả thử:

  | Tình huống | Kết quả |
  |---|---|
  | `CAM_PREVIEW_SINK="jpegenc ! multifilesink"` (không cần X) | 163 khung trong khoảng 11 s (đủ 15 fps), ảnh đúng |
  | MobaXterm thật qua Tailscale (`DISPLAY=localhost:10.0`) | Cửa sổ `tapo_c222` 640×360 hiện trên Windows, đúng hình. Vẽ khoảng 5 fps (23 lần `XPutImage` / 5 s), không lỗi |
  | `DISPLAY=:99` (không có X) | Báo `Could not initialise X output`, tắt preview, camera vẫn chạy |

- Lần đầu "không thấy hình": cửa sổ có mở nhưng nằm ở màn hình thứ hai / phía sau,
  hoặc chạy thiếu `CAM_PREVIEW=1`, hoặc chạy trong terminal VS Code (không có `DISPLAY`).

### Bước 11: Tách giải mã và RGA sang luồng riêng (module `pipeline/`)

- Trước đây MPP + RGA + preview chạy ngay trong callback của **luồng nhận**. Thêm việc nặng
  (NPU khoảng 55 ms/khung) vào đó thì luồng nhận đứng chờ, appsink đầy, mất gói, watchdog tưởng camera rớt.
- Giờ mỗi camera có 2 luồng:
  ```
  luồng nhận (RtspSource)                 luồng giải mã (DecodeWorker)
  RTSP → khung nén ──submit()──► hàng đợi 8 khung ──► MPP → NV12 → RGA → preview
                     copy, không chặn
  ```
- **`BoundedQueue<T>`** (header-only): `tryPush()` **không bao giờ chặn**, đầy thì trả về `false`.
  `pop(timeout)` chờ bằng `condition_variable`. `close()` cho luồng đọc thoát ngay.
- **`DecodeWorker`**: sở hữu `MppDecoder` và luồng giải mã. `submit()` copy khung nén vào hàng đợi
  (vài chục KB, rất nhanh). `onFrame` (RGA, preview) chạy trên luồng giải mã.
- **Khi hàng đợi đầy:** bỏ khung mới tới, rồi **bỏ tiếp tới khung I kế tiếp**. Các khung P sau
  tham chiếu tới khung đã bỏ, nên có giải mã cũng ra ảnh vỡ. Kết quả: ảnh khựng chứ không vỡ hình.
- `main`: thứ tự khai báo trong `Running` là `toYolo, toPreview, preview, worker, src`.
  Khi hủy: luồng nhận dừng trước → luồng giải mã dừng → rồi mới hủy RGA và cửa sổ.
- Kết quả thử:

  | Tình huống | Kết quả |
  |---|---|
  | Tapo 2560×1440, bình thường | 15 fps, `q=2–3`, `drop=0`, CPU khoảng 11% của 1 nhân, Ctrl+C thoát sạch |
  | `CAM_TEST_SLOW_MS=100` (mỗi khung mất khoảng 115 ms; biến chỉ để thử, đã gỡ sau đó) | Luồng nhận **không bị ảnh hưởng**: vẫn `online`, 27 gói/s, `reconnect=0`. Hàng đợi đầy (`q=8`) → bỏ tới khung I → giải mã tiếp. Trung bình khoảng 2,5 fps, ảnh không vỡ |

- **Ghi chú cho bước NPU:** bài thử chậm cho thấy nếu bỏ khung ở **trước** bộ giải mã, mỗi lần đầy là mất
  cả một GOP (Tapo khoảng 2 s). Vì vậy NPU **không** chạy trên luồng giải mã. Luồng giải mã (nhanh, 15 fps)
  phải giải mã mọi khung, rồi đưa ảnh 640×640 sang luồng NPU qua một "ô chứa khung mới nhất".
  NPU chậm thì chỉ bỏ ảnh đã giải mã, không ảnh hưởng tới việc giải mã.

### Bước 12: Nhận diện vật thể trên NPU (module `detect/`)

- Thiết kế: xem [Thiết kế nhận diện](#thiết-kế-nhận-diện-module-detect-đã-làm-ở-bước-12). Tóm tắt:
  `main` và luồng NPU chỉ biết giao diện `Detector`; mỗi model chỉ viết phần giải output;
  phần chung (nạp `.rknn`, chạy NPU, NMS, nhãn) viết một lần.
- **Config**: thêm mục `models` và trường `model` cho camera. `loadAppConfig()` trả về cả model lẫn camera.
  Không kiểm tra `type` trong config: danh sách loại model nằm ở factory,
  nên thêm model không phải sửa phần đọc config.
- **`RknnModel`**: nạp file, đọc kích thước vào/ra **từ chính model** (`rknn_query`), nhận ảnh qua
  `rknn_create_mem_from_fd` (RGA ghi, NPU đọc thẳng, CPU không chạm). `dup()` dùng `rknn_dup_context`
  để mỗi camera có context riêng mà dùng chung trọng số.
- **`Yolov5Detector`**: so ngưỡng trên giá trị **int8 thô** trước, chỉ đổi sang float ở các ô có khả năng
  chứa vật thể. Tọa độ đổi về ảnh gốc qua `InputMapping` (vùng ảnh trong ảnh vào model).
- **`DetectWorker`** (luồng NPU), **3 buffer quay vòng**: luồng giải mã RGA vào buffer trống rồi đặt vào
  "ô mới nhất"; luồng NPU lấy ảnh mới nhất. RGA không bao giờ ghi lên ảnh NPU đang đọc, luồng giải mã
  không bao giờ chờ NPU. NPU chậm thì ảnh cũ bị thay (`skip`), không mất GOP.
- **Preview**: khung vật thể được vẽ (viền 2 điểm ảnh, mỗi lớp một màu) lên bản copy của ảnh 640×360.
- **`Running`**: bộ đếm và kết quả khai báo **đầu** struct để sống lâu hơn mọi luồng; thứ tự hủy
  `src → worker → detector → preview`.
- Lỗi model (sai `type`, không có file...) chỉ tắt nhận diện của các camera dùng model đó, camera vẫn chạy.
- Kết quả thử:

  | Tình huống | Kết quả |
  |---|---|
  | Tapo 2560×1440 + YOLOv5s | Giải mã 15 fps, NPU **15 fps**, 55 ms/lần, `skip` gần 0, CPU khoảng 20% của 1 nhân |
  | `detect_image` với ảnh mẫu `bus.jpg` 640×640 | 4 `person` (0,82; 0,82; 0,79; 0,38) + 1 `bus` (0,71), khớp demo của Rockchip |
  | Cùng ảnh kéo về 1280×720 | Cùng vật thể, tọa độ giãn đúng ×2 ngang, ×1,125 dọc → đổi tọa độ letterbox đúng |
  | `type: yolov9` / file model không có | Báo lỗi rõ, camera chạy không nhận diện |
  | `model: coc` (sai tên) / `conf: 1.5` | Báo lỗi config kèm số dòng, không chạy |

### Bước 13: Vẽ khung + nhãn, mã hóa H.264, phát qua mediamtx (module `encode/`)

- **Vì sao không vẽ thẳng lên ảnh MPP giải mã ra**: ảnh đó còn là khung tham chiếu cho các khung sau, vẽ lên
  sẽ làm hỏng hình. Nên RGA copy + thu nhỏ sang 1 buffer NV12 riêng (1280×720) rồi mới vẽ.
- **`Nv12Painter`** (`image/`): vẽ viền / nền / chữ thẳng lên mặt Y và UV, không đổi sang RGB.
  Font bitmap 5x7 viết sẵn (A-Z, 0-9, vài ký hiệu). Nhãn dạng `PERSON 82%` trên nền màu của lớp;
  độ dày viền và cỡ chữ theo chiều cao video (720p: viền 3, chữ cao 18 điểm ảnh).
- **`MppEncoder`** (`encode/`): H.264 High, CBR, IDR mỗi 2 s, **SPS/PPS trước mỗi IDR** (người xem vào giữa chừng
  xem được ngay). Ảnh vào là dma-buf của RGA, import 1 lần (`MPP_BUFFER_TYPE_EXT_DMA`), không copy.
- **`RtspPublisher`** (`encode/`): `appsrc ! h264parse ! rtspclientsink` trên **luồng riêng** với hàng đợi.
  Lần đầu làm chung luồng giải mã thì mỗi lần thử nối lại server làm luồng giải mã chậm (chỉ còn 10 fps)
  → tách luồng. Server tắt: báo 1 lần, thử lại mỗi 3 s; nối lại được thì xin IDR ngay.
  rtspclientsink báo PLAYING **trước** khi báo lỗi kết nối, nên chỉ coi là "đang phát" khi PLAYING 1 s không lỗi.
- **`StreamOutput`** (`pipeline/`): ghép RGA → vẽ kết quả nhận diện **gần nhất** → mã hóa → phát. Chạy trên
  luồng giải mã, khoảng 14 ms/khung. NPU chạy song song nên khung vẽ có thể trễ 1–2 khung so với hình.
- Config: mục `stream` cho từng camera, `stream_server` chung. In thêm dòng `out=` mỗi giây.
- `mpp_set_log_level(MPP_LOG_WARN)`: tắt log mức info của MPP (`fps chg ...` mỗi khi fps camera dao động).
- **Sửa lỗi tiềm ẩn từ bước 8**: buffer giải mã của MPP cấp phát không giới hạn vùng nhớ. Khi dùng thêm bộ nhớ
  (bộ mã hóa), một số buffer rơi **trên 4 GB**, RGA2 từ chối (`dmesg`: `RGA_MMU unsupported memory larger than 4G`)
  → cứ 3 khung mất 1. Sửa: thêm cờ `MPP_BUFFER_FLAGS_DMA32` khi tạo buffer group của decoder.
  RgaResizer NV12 giờ căn số dòng lên bội 16 cho bộ mã hóa.
- Kết quả thử:

  | Tình huống | Kết quả |
  |---|---|
  | Tapo 2560×1440 → phát 1280×720 | `ffprobe`: H.264 High 1280×720; ghi lại 4,8 s được 72 khung (**15 fps**), khoảng 2 Mbit/s, 14 ms/khung |
  | Ảnh lấy từ luồng phát | Khung + nhãn `PERSON 36%`, `CHAIR 44%`, `LAPTOP 29%` đúng vị trí, chữ đọc rõ |
  | Chưa chạy mediamtx | Báo lỗi 1 lần, camera + NPU vẫn chạy 15 fps, tự thử lại |
  | Tắt mediamtx giữa chừng rồi bật lại | Báo lỗi 1 lần, tự nối lại, `ffprobe` đọc được luồng |
  | CPU | cam_manager khoảng 25% của 1 nhân, mediamtx khoảng 3% |

### Giao diện web (nhánh `web-ui`, bước A–F)

Quay về bản trước khi có web: `git switch master` (hoặc `git switch --detach v1.0-truoc-web`) rồi build lại.

- **Chạy:** như cũ (mediamtx + `./build/cam_manager`), rồi mở `http://<IP của Pi>:8080/`.
  Đổi cổng bằng biến môi trường `CAM_WEB_PORT`.
- **Thẻ** (đổi theo địa chỉ `#live`, `#settings`..., tải lại trang vẫn đúng thẻ):
  - **Trực tiếp** `#live`: 1 camera chạy thì video chiếm toàn vùng, 2 camera thì chia đôi. Khung log ở bên phải
    (lọc theo camera, dòng "phát hiện ..." màu xanh, lỗi màu đỏ). Thanh dưới là các camera đang tắt (nút Bật / Sửa).
    Rời thẻ này thì video được gỡ ra, không tải nữa.
  - **Cài đặt** `#settings`: bảng camera (Thêm / Sửa / Bật / Tắt), quản lý model, nơi lưu sự kiện, xung nhịp NPU.
  - **Hệ thống** `#system`: nhiệt độ chip (kèm ngưỡng hạ xung đọc từ hệ thống), CPU %, NPU (ước tính =
    lần nhận diện/giây × ms mỗi lần, vì tải NPU thật của driver cần root), RAM, thẻ nhớ, tần số NPU / bộ mã hoá /
    giải mã / GPU, thời gian máy chạy. Chỉ đọc `/api/system` khi thẻ đang mở.
  - **Vùng** `#zones`: vẽ vùng cảnh báo đè lên video của camera, xem mục "Vùng cảnh báo".
  - **Sự kiện** `#events`: sự kiện đã lưu theo ngày (phát hiện, vào vùng, lỗi), lọc camera / loại / lớp, đếm theo lớp.
  - **Thử nghiệm**: để trống, chờ làm. Chức năng mới thử ở thẻ Thử nghiệm trước.
- **Góc phải**: nút ☾ Tối / ☀ Sáng (nhớ trong trình duyệt; lần đầu theo cài đặt của máy). Mất kết nối thì hiện chữ đỏ.
  Màn hình hẹp thì video xếp dọc, log xuống dưới.
- **Video:** nhúng trang WebRTC của mediamtx (`:8889/<tên camera>/`). Camera không có mục `stream`
  thì ô video chỉ hiện chữ.
- **Cách sửa cấu hình:** ghi ra `cameras.yaml.tmp` → đọc lại bằng `loadAppConfig()` (kiểm tra y như lúc
  khởi động) → hợp lệ mới thay `cameras.yaml`, bản cũ chép sang `cameras.yaml.bak`. Chỉ camera bị đổi
  khởi động lại. **Chú thích `#` trong file sẽ mất** khi web ghi lại.
- **Model** (thẻ Cài đặt): thêm, sửa, bỏ. Mọi thứ nằm trong thư mục `models/` của chương trình,
  xem mục "Thư mục model" bên dưới.

| Thành phần | File |
|---|---|
| Các luồng của 1 camera | `pipeline/camera_pipeline.*` |
| Giữ cấu hình + camera đang chạy (tối đa 2) | `app/camera_manager.*` |
| Số đo của máy cho thẻ Hệ thống | `app/system_info.*` |
| Lưu sự kiện ra file, dọn theo ngày / dung lượng, liệt kê ổ | `app/event_store.*` |
| HTTP + API, cpp-httplib 0.18.3 (1 file header) | `app/web_server.*`, `third_party/httplib.h` |
| Log cho web | `app/event_log.hpp`, `camera::logSink()` trong `log.hpp` |
| Trang web | `web/index.html`, `web/style.css`; JS: `app.js` (chung: API, chuyển thẻ), `live.js`, `settings.js`, `zones.js`, `events.js`, `system.js` (mỗi thẻ một file, lỗi một file không làm hỏng thẻ khác) |

| API | Việc |
|---|---|
| `GET /api/state` | cấu hình + số đo từng camera (JSON, không có mật khẩu) |
| `GET /api/events` | log trực tiếp (Server-Sent Events) |
| `POST /api/npu` | xung nhịp NPU (`mhz`, 0 = tự động), lưu vào `cameras.yaml` |
| `GET /api/history`, `/api/history/<ngày>` | các ngày có sự kiện / sự kiện của 1 ngày |
| `GET`, `POST /api/storage` | nơi lưu sự kiện + các ổ chọn được / đổi ổ, `keep_days`, `max_mb` |
| `GET /api/system` | nhiệt độ, CPU, RAM, thẻ nhớ, tần số (đọc `/proc`, `/sys`) |
| `POST /api/cameras` | thêm / sửa (form-data; `original` = tên đang sửa; mật khẩu trống = giữ cũ) |
| `POST /api/cameras/<tên>/enable`, `/disable` | bật / tắt |
| `POST /api/cameras/<tên>/zones` | thay toàn bộ vùng cảnh báo (JSON `{"zones_only": bool, "zones": [...]}`), áp dụng ngay |
| `DELETE /api/cameras/<tên>` | xoá khỏi cấu hình |
| `POST /api/models` | thêm / sửa model (form-data; `original` = tên đang sửa; không gửi file = giữ file cũ) |
| `DELETE /api/models/<tên>` | bỏ model |

Kết quả thử (camera Tapo thật; các bài thử ghi cấu hình chạy trên **bản sao** của `cameras.yaml`):

| Tình huống | Kết quả |
|---|---|
| Sau khi tách `CameraPipeline` (bước A) | Log giống trước: dec 25, NPU 16, out 25, `drop=0` |
| 2 ô cùng đọc camera Tapo, 2K@25 mỗi ô | NPU ~7 lần/s mỗi ô (tổng ~14), out 24–25 fps, **q lên 7–8, 1 lần nghẽn bỏ 30 khung** → sát giới hạn |
| Bật ô 2 / sửa ô 2 / đổi model ô 2 / tắt / xoá | Ô 1 suốt 44 s: OFFLINE 0, drop 0, reconnect 0 |
| Thêm camera thứ 3 | Từ chối: "đã đủ 2 camera đang chạy" |
| `latency_ms` = 99999 | Từ chối kèm dòng lỗi, file không đổi |
| Sửa camera, để trống mật khẩu | Giữ mật khẩu cũ, camera online lại |
| Tải YOLOv5 hợp lệ / tải file hỏng | Nhận / từ chối "rknn_init lỗi -6", file hỏng bị xoá |
| Bỏ model đang dùng | Từ chối; đổi model của camera rồi bỏ thì xoá cả file |
| `/api/state` | Không có mật khẩu |

Thử phần thêm / sửa / bỏ model (bản sao cấu hình, 1 camera giả dùng model `coco`):

| Tình huống | Kết quả |
|---|---|
| Sửa ngưỡng + lớp, không gửi file | `models.yaml` đổi, file giữ nguyên, camera dùng model tự tắt → bật lại |
| Sửa kèm file `.rknn` + nhãn mới | File mới `coco-1.rknn`, `coco-1.txt`; file cũ bị xoá |
| Sửa kèm file `.rknn` hỏng | Từ chối "rknn_init lỗi -6", file hỏng bị xoá, cấu hình không đổi |
| `conf` = 2 / model không có | Từ chối kèm lý do |
| Gửi tên khác khi sửa | Bỏ qua, tên giữ nguyên (không đổi tên model) |
| `cameras.yaml` còn mục `models` | Không chạy, báo "mục 'models' đã chuyển sang file .../models/models.yaml" |
| Chưa có `models.yaml` | Coi như chưa có model; camera chọn model thì báo tên model chưa có |

Còn thiếu / cần biết:

- **Chưa có đăng nhập (bước G)**: ai vào được cổng 8080 đều xem và sửa được cấu hình. Chỉ dùng trong LAN
  hoặc Tailscale, không mở cổng ra Internet.
- **Đã xem trên Chrome (Windows, LAN)**: video WebRTC, khung + nhãn, dòng FPS/NPU, số đo, khung log đều hiện đúng.
  Hai lỗi chỉ lộ ra trên trình duyệt đã sửa: khai báo trùng biến làm cả `app.js` không chạy (`d29a94b`),
  video cao quá màn hình đè lên thanh dưới (`abcc844`). Chưa thử hết các form (thêm camera, tải model) trên trình duyệt.
- Khung log trên web hiện tài khoản + IP camera (mật khẩu đã che `***`) như log ở terminal.
- 2 camera 2K@25 làm luồng giải mã sát giới hạn: nên đặt camera **20 fps** khi chạy 2 camera.
- `cameras.yaml` đang có quyền `644` dù chứa mật khẩu; web giữ nguyên quyền cũ khi ghi. Nên `chmod 600`.

### Lưu sự kiện

Mỗi lần một lớp **xuất hiện** (vắng ≥ 3 giây rồi mới thấy lại, giống dòng "phát hiện" trong log) và mỗi
**dòng lỗi** đều được lưu, mỗi ngày một file:

```
events/2026-12-09.jsonl
  {"t":"14:32:05","cam":"cam_1","type":"hit","label":"person","score":82}
  {"t":"14:40:11","cam":"cam_2","type":"error","text":"LỖI từ src: ..."}
```

- **Mặc định** lưu ở `events/` của chương trình (ổ hiện tại), giữ 30 ngày, tối đa 2048 MB.
  Đổi ở thẻ Cài đặt → Lưu trữ sự kiện (ghi vào mục `events` của `cameras.yaml`).
- **Dọn** lúc khởi động, mỗi giờ và khi đổi cài đặt: xoá ngày quá hạn, vượt dung lượng thì xoá ngày cũ nhất
  (không xoá hôm nay; hôm nay một mình đã vượt thì tạm ngừng ghi và báo).
- **Ổ ngoài** (USB / SATA / NVMe): web chỉ liệt kê ổ **đang gắn** trong hệ thống, lưu vào `<ổ>/cam-manager-events`.
  Ổ phải cho user chạy chương trình ghi được. Web không cho gõ đường dẫn tuỳ ý (chưa có đăng nhập).
- **Rút ổ ra**: thư mục trên ổ biến mất → chương trình **ngừng ghi và báo** (log + thẻ Sự kiện), không tự tạo
  lại thư mục trên ổ hệ thống; cắm lại là ghi tiếp. Thư mục mặc định thì tự tạo.
- Ghi ở **luồng riêng**: ổ chậm / treo không làm chậm luồng NPU (hàng đợi tối đa 1000 sự kiện, quá thì bỏ và đếm).
- Chưa có ảnh chụp (bước sau).

Thử (chương trình thử riêng `EventStore` trên thư mục tạm + API trên bản sao cấu hình):

| Tình huống | Kết quả |
|---|---|
| File ngày 100 ngày trước / 5 ngày trước, giữ 30 ngày | Xoá / giữ; file lạ trong thư mục không đụng tới |
| Tổng vượt 10 MB | Xoá ngày cũ nhất tới khi dưới giới hạn |
| Rút ổ → ghi → cắm lại | Ngừng ghi, báo 1 lần, không tạo lại thư mục; cắm lại ghi tiếp |
| Hôm nay một mình vượt giới hạn | Ngừng ghi, báo "đã đầy giới hạn" |
| `GET /api/history/../../etc/passwd` | Không đọc được gì |
| `POST /api/storage` thư mục ngoài danh sách / `keep_days`=0 / `max_mb`=chữ | Từ chối |

### Vùng cảnh báo

Mỗi camera có tối đa 16 vùng, mỗi vùng là một đa giác 3..32 điểm. Tọa độ 0..1 theo ảnh camera
(đổi độ phân giải phát lại không phải vẽ lại). Lưu trong mục `zones` của camera trong `cameras.yaml`.

- **Vẽ** ở thẻ Vùng: chọn camera → "+ Vẽ vùng mới" → bấm lên hình để thêm điểm, kéo điểm để chỉnh
  → đặt tên, lớp cần báo, kiểu tính → Lưu vùng. Lưu là áp dụng ngay, camera không khởi động lại.
  Camera phải bật "Phát lại lên web" mới có hình để canh (không có vẫn vẽ được).
- **Kiểu tính "vào vùng"** (`rule`):
  - `touch` - khung vật thể chạm vùng. Hợp camera trong nhà, đặt gần (người bị cắt ở mép hình).
  - `foot` - điểm giữa cạnh dưới khung (chỗ chân chạm đất) trong vùng. Hợp camera nhìn xuống sân, cổng:
    người đứng trước vùng không bị báo nhầm.
  - `center` - tâm khung trong vùng.
- **Khi vùng đang trống có vật thể vào**: log `[cam_1] vào vùng cong: person 82%`, lưu sự kiện
  `{"t":"..","cam":"cam_1","type":"zone","zone":"cong","label":"person","score":82}`,
  viền vùng trên video đổi vàng → đỏ, thẻ Trực tiếp hiện nhãn đỏ "CẢNH BÁO: cong".
  Hết vật thể **3 giây** mới coi là trống lại: một người đứng lâu chỉ tạo 1 sự kiện.
- **Chỉ nhận diện trong vùng** (`zones_only`): vật thể ngoài mọi vùng không vẽ khung, không ghi "phát hiện".
  AI vẫn chạy cả khung hình (chưa cắt vùng trước khi đưa vào model). Không có vùng nào đang bật thì không có tác dụng.
- Lớp của vùng phải nằm trong các lớp model giữ lại (`classes` của model), không thì vùng không bao giờ báo.
- Sửa camera bằng form ở thẻ Cài đặt không làm mất vùng.
- Chưa có: chụp ảnh / gửi tin khi báo, hẹn giờ, báo khi đứng lâu hoặc khi vật biến mất.

Thử (hình học bằng chương trình thử riêng, API trên bản sao cấu hình):

| Tình huống | Kết quả |
|---|---|
| Điểm trong / ngoài vùng lõm (chữ L) | Đúng |
| Người đứng gần camera, khung phủ từ giữa xuống đáy, vùng nhỏ giữa hình | `foot`, `center`: không báo; `touch`: báo |
| Khung bao trùm hết vùng / khung cắt cạnh vùng / khung ngoài vùng | `touch`: báo / báo / không |
| Vẽ đường viền có điểm nằm ngoài ảnh | Kẹp trong ảnh, không ghi tràn (ASan) |
| Dưới 3 điểm, tọa độ ngoài 0..1, trùng tên, thiếu tên, `rule` lạ, JSON hỏng, camera không có | Từ chối, báo lý do |
| Sửa camera bằng form | Vùng và `zones_only` giữ nguyên |

### Xung nhịp NPU

Mặc định **Tự động**: driver (`rknpu_ondemand`) tự chọn mức, đo được nó thường giữ 600 MHz dù NPU bận gần 100%.
Thẻ Cài đặt → NPU cho chọn cố định 200…900 MHz; mức chọn lưu vào `cameras.yaml` (`npu_mhz`), khởi động lại vẫn giữ.
Chương trình chỉ ghi `min_freq` / `max_freq` (cố định X: min = max = X; tự động: min = thấp nhất, max = cao nhất),
không đổi bộ điều chỉnh của driver.

Hai file đó mặc định chỉ root ghi được. **Chạy một lần** script tạo luật udev cho nhóm `video`
(user `orangepi` đã ở trong nhóm này); luật tự áp dụng mỗi lần bật máy, chương trình vẫn chạy quyền thường.
Chạy lại nhiều lần cũng không sao:

```bash
./setup_npu_freq.sh    # hỏi mật khẩu sudo, cuối cùng in "OK: nhóm video đã ghi được xung nhịp NPU"
```

Chưa cài thì web báo "không có quyền ghi ... → chạy ./setup_npu_freq.sh một lần". Xung cao thì chip nóng hơn: xem thẻ Hệ thống
(chip hạ xung từ 75 °C).

### Thư mục model `models/`

Model nằm hết trong thư mục `models/` của chương trình (không nằm trong git, giống `cameras.yaml`):

```
models/
  models.yaml      danh sách model
  coco.rknn        file model
  coco.txt         file nhãn, mỗi dòng 1 lớp
```

```yaml
models:
  - name: coco                    # tên để camera chọn (chữ không dấu, số, _ -)
    type: yolov5                  # loại model (hiện có: yolov5)
    path: coco.rknn               # đường dẫn tương đối = tính từ thư mục models/
    labels: coco.txt              # không bắt buộc
    conf: 0.4                     # ngưỡng điểm 0..1
    nms: 0.3                      # ngưỡng NMS 0..1
    classes: [person]             # chỉ giữ các lớp này (tên trong file nhãn), bỏ dòng = tất cả
```

- **Thêm** (web): chọn file `.rknn` (+ nhãn) → lưu thành `models/<tên>.rknn`, `<tên>.txt` → nạp thử lên NPU,
  lỗi thì xoá file và không ghi gì.
- **Sửa** (web): đổi loại, `conf`, `nms`, lớp; chọn file mới nếu muốn thay (trống = giữ file cũ). Không đổi tên.
  File mới ghi sang tên khác (`<tên>-1.rknn`), nạp thử được mới thay, rồi xoá file cũ. Camera đang dùng
  model này tự khởi động lại.
- **Bỏ** (web): chỉ khi không camera nào dùng; xoá luôn file trong `models/`.
- Mỗi lần ghi, bản trước của `models.yaml` được giữ ở `models.yaml.bak`.
- Đường dẫn tuyệt đối (vd `/opt/...`) vẫn dùng được, nhưng web không bao giờ xoá file ngoài `models/`.
- Mang sang máy khác: chép nguyên thư mục `models/`.

### Thêm một loại model mới

Ví dụ thêm YOLOv8:

1. Tạo `src/detect/yolov8_detector.cpp`: copy `yolov5_detector.cpp`, giữ phần nạp model / NMS / nhãn,
   chỉ viết lại `input()` (nếu khác) và phần giải output trong `detect()`.
2. Khai báo `makeYolov8()` trong `src/detect/detectors.hpp`, thêm dòng `{"yolov8", makeYolov8}`
   vào bảng trong `src/detect/detector_factory.cpp`, thêm file `.cpp` vào thư viện `detect` trong `CMakeLists.txt`.
3. Thêm model qua web (loại `yolov8`), hoặc chép file vào `models/` rồi khai báo trong `models/models.yaml`:
   ```yaml
   models:
     - name: v8
       type: yolov8
       path: yolov8n.rknn
       labels: labels.txt
   ```
4. Khi thêm, web nạp thử model lên NPU (file sai thì báo lỗi ngay). Chọn model cho camera rồi xem khung
   trên video và dòng "phát hiện ..." trong khung log.

Không phải sửa `main.cpp`, `DetectWorker`, phần RGA hay phần đọc config.

---

## Cách thử khi không có camera

Dùng mediamtx để tự phát một luồng RTSP giả ngay trên board.

Terminal 1:

```bash
cd ~/rockchip/mediamtx && ./mediamtx mediamtx.yml
```

Terminal 2:

```bash
ffmpeg -re -f lavfi -i testsrc=size=640x360:rate=15 -pix_fmt yuv420p -c:v libx265 -preset ultrafast -tune zerolatency -x265-params keyint=30 -f rtsp -rtsp_transport tcp rtsp://127.0.0.1:8554/test
```

**Bắt buộc có `-pix_fmt yuv420p`.** `testsrc` tạo ảnh RGB. Nếu thiếu tùy chọn này, x265 sẽ mã hóa ra
H.265 4:4:4 mà phần cứng MPP không giải mã được.

Trong config, dùng `url: rtsp://127.0.0.1:8554/test` và `codec: h265`.
Tắt ffmpeg (Ctrl+C) để thử kết nối lại. Tạm dừng ffmpeg (`kill -STOP <pid>`) để thử watchdog.

### Xem hình camera bằng lệnh GStreamer (không qua cam_manager)

Thường thì dùng `CAM_PREVIEW=1` là đủ. Lệnh dưới đây hữu ích khi muốn xem camera mà không chạy chương trình.
Phiên SSH của MobaXterm phải bật **X11-Forwarding**. Board cũng cần có `xauth`.

```bash
gst-launch-1.0 rtspsrc location="$CAM_URL" latency=200 protocols=tcp ! rtph265depay ! h265parse ! avdec_h265 ! videoconvert ! ximagesink sync=false handle-events=false
```

- `handle-events=false` là bắt buộc: X server của MobaXterm không hỗ trợ XInput2.
- Nên xem `stream2`: GStreamer chưa có plugin MPP, nên phải giải mã bằng CPU.

---

## Lộ trình

Đã xong:

- [x] Khung dự án, CMake, IntelliSense
- [x] Đọc và kiểm tra config YAML
- [x] `RtspSource`: nhận khung H.264/H.265 qua appsink, dựng bằng GStreamer API
- [x] Tự kết nối lại, watchdog, backoff
- [x] `mpp_decoder`: giải mã H.265/H.264 bằng phần cứng ra NV12 dma-buf
- [x] RGA: resize NV12 thành RGB 640×640 letterbox và BGRX 640×360, zero-copy qua dma-buf
- [x] Preview: hiển thị ảnh BGRX 640×360 qua X11 (MobaXterm), bật bằng `CAM_PREVIEW=1`
- [x] Tách giải mã + RGA sang luồng riêng, hàng đợi không chặn luồng nhận
- [x] NPU: YOLOv5s bằng `librknnrt` 2.5.0, luồng riêng lấy ảnh mới nhất, thiết kế để thêm model khác
- [x] Vẽ khung + nhãn, mã hóa H.264 bằng MPP, phát qua RTSP/WebRTC (mediamtx)

Chưa làm (theo thứ tự nên làm):

- [ ] Thêm model thứ 2 (vd YOLOv8) theo mục [Thêm một loại model mới](#thêm-một-loại-model-mới)
- [ ] `UsbSource`: `v4l2src ! image/jpeg ! appsink`. Tách lớp cha `GstSource` dùng chung
      vòng đời, watchdog và kết nối lại. `createSource(cfg)` trả về đúng loại nguồn
- [ ] `mpp_decoder` cho MJPEG (camera USB)
- [ ] `frame_stats`: chuyển phần đếm fps/bitrate ra khỏi `main`
- [ ] Tạo `config/cameras.example.yaml`
- [ ] Bỏ độ trễ 1 khung của MPP (put/get bất đồng bộ)
- [ ] Chạy như service (systemd), đường dẫn config `/etc/cam-manager/`

---

## Ghi chú kỹ thuật

| Chủ đề | Ghi nhớ |
|---|---|
| Đường dẫn tương đối | Tính theo **thư mục đang đứng**, không tính theo vị trí file chương trình |
| `g_object_set` | Không tự đổi kiểu. Xem kiểu thuộc tính bằng `gst-inspect-1.0 <element>` |
| Ref count | Hàm `get_*` hoặc `get_by_*` trả về +1 ref, phải `gst_object_unref`. `gst_bin_add` nhận floating ref |
| Callback khung | Chạy trên luồng của source, nên phải xử lý nhanh và chỉ đụng tới biến atomic hoặc biến có khóa |
| Signal handler | Chỉ bật cờ `std::atomic<bool>`. Không gọi log hay GStreamer trong đó |
| Lỗi `expected ';'` | Thường do dòng **phía trên** thiếu `;`, ví dụ sau `}` của `struct` |
| Bỏ khung nén | Bỏ 1 khung P thì phải bỏ tiếp tới khung I. Muốn bỏ khung mà không mất GOP thì bỏ **sau** khi giải mã |
| Buffer dùng chung 2 luồng | Một luồng ghi (RGA), một luồng đọc (NPU) → 3 buffer quay vòng, không bao giờ ghi lên buffer đang đọc |
| Đăng ký tự động trong thư viện tĩnh | Biến static tự đăng ký có thể bị linker bỏ → dùng bảng viết tay trong factory |
| Thứ tự hủy thành viên | Ngược với thứ tự khai báo. Thứ được dùng bởi một luồng phải sống lâu hơn luồng đó |
| Stride | Mỗi dòng ảnh trong bộ nhớ dài `horStride` byte (≥ width). Đọc ảnh phải nhảy theo stride |
| Phần cứng MPP | Chỉ giải mã H.264/H.265 4:2:0 (8-bit, H.265 có thể 10-bit). Không hỗ trợ 4:4:4/RGB |
| dma-buf và cache | CPU đọc dữ liệu phần cứng vừa ghi thì phải `DMA_BUF_IOCTL_SYNC` trước, nếu không có thể đọc phải dữ liệu cũ trong cache |
| RGA2 (RK3566) | Chỉ truy cập được bộ nhớ dưới 4 GB: tự cấp phát thì dùng heap `system-dma32`, buffer của MPP thì thêm cờ `MPP_BUFFER_FLAGS_DMA32`. Lỗi này **thỉnh thoảng** mới xảy ra (tùy buffer rơi vào đâu) → xem `dmesg`. Rect YUV phải là số chẵn |
| Vẽ lên ảnh giải mã | Không vẽ lên buffer của decoder (là khung tham chiếu) → copy bằng RGA rồi mới vẽ |
