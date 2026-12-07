# cam-manager

Chương trình C++ quản lý camera cho hệ thống camera AI trên **Orange Pi 3B (Rockchip RK3566)**.
Đọc luồng video từ camera IP (RTSP) và camera USB. Mục tiêu tiếp theo là giải mã bằng MPP,
resize bằng RGA, nhận diện vật thể bằng NPU, rồi phát lại qua RTSP/WebRTC.

| | |
|---|---|
| Phần cứng | Orange Pi 3B, RK3566 (4× Cortex-A55, NPU 0.8 TOPS), RAM 4 GB |
| Hệ điều hành | Debian 12 (bookworm), kernel 5.10.160-rockchip-rk356x |
| Ngôn ngữ | C++17, CMake |
| Thư viện | GStreamer 1.22 (`gstreamer-1.0`, `gstreamer-app-1.0`), yaml-cpp 0.7 |
| Camera đã thử | Tapo C222 (RTSP, H.265 2560×1440, có luồng audio PCMA), Logitech C310 (USB, MJPEG) |

---

## Trạng thái hiện tại

**Đã xong:** đọc config YAML (có kiểm tra lỗi), và nguồn RTSP tự kết nối lại.
Camera Tapo chạy ổn định khoảng **23–28 fps, 1.3–2.8 Mbit/s**, nhấn Ctrl+C thì thoát sạch.

```
[tapo_c222] kết nối rtsp://admin:***@192.168.1.100:554/stream1
[tapo_c222] đã nối pad video/H265
[tapo_c222] đã nhận khung đầu tiên
[tapo_c222] bỏ qua pad audio/PCMA
[tapo_c222] online 26 fps  1441 kbit/s  key=0  reconnect=0
[tapo_c222] online 27 fps  2833 kbit/s  key=1  reconnect=0
```

**Chưa làm:** nguồn USB, giải mã MPP, RGA, NPU, phát lại video. Xem mục [Lộ trình](#lộ-trình).

---

## Cấu trúc thư mục

```
cam-manager/
├── CMakeLists.txt              # thư viện "camera" + chương trình cam_manager
├── setup.sh                    # cài gói cần thiết (apt)
├── config/
│   └── cameras.yaml            # danh sách camera (CHỨA MẬT KHẨU, đã .gitignore)
├── include/camera/
│   ├── camera_config.hpp       # struct CameraConfig, loadCameraConfig()
│   ├── encoded_frame.hpp       # struct EncodedFrame (1 khung H.264/H.265 đã nén)
│   ├── rtsp_source.hpp         # class RtspSource
│   ├── log.hpp                 # logLine(): in log an toàn khi nhiều luồng
│   └── frame_stats.hpp         # (trống, chưa làm)
├── src/
│   ├── main.cpp                # đọc config → chạy các camera → in fps mỗi giây
│   └── camera/
│       ├── camera_config.cpp   # đọc + kiểm tra YAML
│       ├── rtsp_source.cpp     # pipeline GStreamer, watchdog, kết nối lại
│       └── frame_stats.cpp     # (trống, chưa làm)
├── tools/
│   ├── fail_test.cpp           # thử hàm fail() báo số dòng YAML (không build mặc định)
│   └── demo.yaml
└── .vscode/c_cpp_properties.json   # trỏ IntelliSense tới build/compile_commands.json
```

---

## Cài đặt và build

### 1. Cài gói (một lần)

```bash
bash setup.sh
```

Các gói chính: `libgstreamer1.0-dev`, `libgstreamer-plugins-base1.0-dev`, `gstreamer1.0-plugins-{good,bad,ugly}`,
`gstreamer1.0-rtsp`, `libyaml-cpp-dev`, `cmake`, `ninja-build`, `pkg-config`.

### 2. Build

```bash
cd ~/cam-manager && cmake -S . -B build && cmake --build build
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

---

## File cấu hình `config/cameras.yaml`

```yaml
cameras:
  - name: tapo_c222
    type: rtsp                    # rtsp | usb (mặc định rtsp)
    url: rtsp://192.168.1.100:554/stream1
    username: admin
    password: "mật khẩu thật"     # ghi bình thường, kể cả @; code tự mã hóa vào URL
    # password_env: CAM1_PASS     # hoặc lấy từ biến môi trường
    codec: h265                   # h264 | h265
    latency_ms: 200               # 0..5000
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
| Không trùng | Hai camera cùng `name`, hoặc hai camera USB cùng `device` |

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
  | Tapo thật | 23–28 fps, thoát sạch |

---

## Cách thử khi không có camera

Dùng mediamtx để tự phát một luồng RTSP giả ngay trên board.

Terminal 1:

```bash
cd ~/rockchip/mediamtx && ./mediamtx mediamtx.yml
```

Terminal 2:

```bash
ffmpeg -re -f lavfi -i testsrc=size=640x360:rate=15 -c:v libx265 -preset ultrafast -tune zerolatency -x265-params keyint=30 -f rtsp -rtsp_transport tcp rtsp://127.0.0.1:8554/test
```

Trong config, dùng `url: rtsp://127.0.0.1:8554/test` và `codec: h265`.
Tắt ffmpeg (Ctrl+C) để thử kết nối lại. Tạm dừng ffmpeg (`kill -STOP <pid>`) để thử watchdog.

### Xem hình camera (qua X11 của MobaXterm)

Phiên SSH của MobaXterm phải bật **X11-Forwarding**. Board cũng cần có `xauth`.

```bash
gst-launch-1.0 rtspsrc location="$CAM_URL" latency=200 protocols=tcp ! rtph265depay ! h265parse ! avdec_h265 ! videoconvert ! ximagesink sync=false handle-events=false
```

- `handle-events=false` là bắt buộc: X server của MobaXterm không hỗ trợ XInput2.
- Nên xem `stream2`: GStreamer chưa có plugin MPP, nên phải giải mã bằng CPU.

---

## Lộ trình

- [x] Khung dự án, CMake, IntelliSense
- [x] Đọc và kiểm tra config YAML
- [x] `RtspSource`: nhận khung H.264/H.265 qua appsink, dựng bằng GStreamer API
- [x] Tự kết nối lại, watchdog, backoff
- [ ] Commit git lần đầu và tạo `config/cameras.example.yaml`
- [ ] `UsbSource`: `v4l2src ! image/jpeg ! appsink`. Tách lớp cha `GstSource` dùng chung
      vòng đời, watchdog và kết nối lại. `createSource(cfg)` trả về đúng loại nguồn
- [ ] `frame_stats`: chuyển phần đếm fps/bitrate ra khỏi `main`
- [ ] `mpp_decoder`: giải mã H.265/H.264 bằng phần cứng (`librockchip_mpp`, đã có trong `~/rockchip/prefix`)
- [ ] RGA: resize NV12 thành RGB 640×640, dùng chung DMA buffer, không copy qua CPU
- [ ] NPU: YOLOv5s bằng `librknnrt` 2.5.0 (khoảng 18 fps theo đo đạc trước đây)
- [ ] Vẽ khung, mã hóa H.264 bằng MPP, phát qua RTSP/WebRTC (mediamtx)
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
