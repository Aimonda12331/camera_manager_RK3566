#!/usr/bin/env bash
# =============================================================================
# setup.sh - Cài mọi thứ cam-manager cần trên Orange Pi 3B (RK3566) mới, rồi build
#
#   ./setup.sh
#
# Các bước (bước nào đã xong thì bỏ qua, chạy lại nhiều lần không sao):
#   1. Gói apt: công cụ build, GStreamer, yaml-cpp                     (sudo)
#   2. Cho user vào nhóm video + render (RGA, dma-buf, NPU)             (sudo)
#   3. MPP (giải mã / mã hóa phần cứng): build từ mã nguồn Rockchip
#   4. librga (RGA): thư viện dựng sẵn của Rockchip
#   5. librknnrt (NPU runtime) 2.5.0
#   6. mediamtx (RTSP / WebRTC server) - tắt RTMP, HLS, SRT, MoQ
#   7. Model mẫu YOLOv5s COCO (nếu ảnh hệ điều hành có sẵn bản demo)
#   8. config/cameras.yaml từ file mẫu (nếu chưa có)
#   9. Build cam_manager
#
# MPP / RGA / RKNN / mediamtx cài ở ~/rockchip (không đụng thư mục hệ thống).
# Phiên bản được ghim đúng bản đã chạy ổn; file tải về được kiểm tra sha256.
# =============================================================================
set -euo pipefail

# ---------- Phiên bản (đổi ở đây nếu muốn nâng cấp) ----------
RK_DIR="$HOME/rockchip"
PREFIX="$RK_DIR/prefix"

MPP_REPO=https://github.com/rockchip-linux/mpp.git
MPP_COMMIT=9b56348cc61393c84662e6d6dd78feae67773a36

RGA_REPO=https://github.com/airockchip/librga.git
RGA_COMMIT=2b32edcb97b601b25683e2941d888c8515da6d55
RGA_VERSION=1.10.6
RGA_SO_SHA256=e150bda757fb5e8a649c429ec7cabaf851aa2a3be554ed494d5519e8790d943b

RKNN_VERSION=2.5.0
RKNN_BASE=https://github.com/airockchip/rknn-toolkit2/raw/v$RKNN_VERSION/rknpu2/runtime/Linux/librknn_api
RKNN_SO_SHA256=4b6cc575bedf8952b13db4b1190fa3b3d2ac213f00be774ff6ccd19d651970c0
RKNN_H_SHA256=2d4160cd868efd7b83a72587e411c16d6972da5876e067bd73665cea778ce666

MTX_VERSION=1.22.1
MTX_TAR=mediamtx_v${MTX_VERSION}_linux_arm64.tar.gz
MTX_URL=https://github.com/bluenviron/mediamtx/releases/download/v$MTX_VERSION/$MTX_TAR
MTX_SHA256=8e87db9faa4f875a1edbae708cfc817ded30ea24a0a249a7f30ae46015d53bf7

DEMO_MODEL=/opt/rknn_yolov5_demo/model/RK356X/yolov5s-640-640.rknn
DEMO_LABELS=/opt/rknn_yolov5_demo/model/coco_80_labels_list.txt

APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"   # thư mục chứa script = thư mục dự án

# ---------- Tiện ích ----------
step() { printf '\n\033[1;34m==> %s\033[0m\n' "$*"; }
skip() { printf '    đã có, bỏ qua: %s\n' "$*"; }
die()  { printf '\033[1;31mLỖI: %s\033[0m\n' "$*" >&2; exit 1; }

# Tải về file tạm, đúng sha256 mới chuyển vào chỗ thật (tải hỏng / bị sửa thì dừng)
fetch() {   # fetch <url> <đích> <sha256>
    local url=$1 dst=$2 sum=$3 tmp
    tmp="$(mktemp "$dst.XXXX")"
    curl -fL --retry 3 -o "$tmp" "$url" || { rm -f "$tmp"; die "không tải được $url"; }
    if ! echo "$sum  $tmp" | sha256sum -c --quiet -; then
        rm -f "$tmp"
        die "sha256 của $(basename "$dst") không khớp (file trên mạng đã đổi?)"
    fi
    mv "$tmp" "$dst"
}

# Lấy đúng 1 commit của repo git (không tải cả lịch sử)
checkout() {   # checkout <repo> <commit> <thư mục>
    local repo=$1 commit=$2 dir=$3
    if [ "$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)" = "$commit" ]; then return; fi
    rm -rf "$dir"
    git init -q "$dir"
    git -C "$dir" fetch -q --depth 1 "$repo" "$commit"
    git -C "$dir" checkout -q FETCH_HEAD
}

# ---------- 0. Kiểm tra máy ----------
[ "$(id -u)" -ne 0 ] || die "chạy bằng user thường (script tự gọi sudo khi cần), không chạy bằng root"
[ "$(uname -m)" = aarch64 ] || die "chỉ hỗ trợ ARM 64-bit (aarch64), máy này là $(uname -m)"
if ! tr -d '\0' < /proc/device-tree/compatible 2>/dev/null | grep -q 'rk356'; then
    echo "CẢNH BÁO: không thấy chip RK356x. Chương trình viết cho RK3566 / RK3568, chip khác có thể không chạy."
fi
mkdir -p "$RK_DIR/src" "$RK_DIR/dl" "$PREFIX/lib/pkgconfig" "$PREFIX/include"

# ---------- 1. Gói apt ----------
step "1/9 Gói apt"
PKGS=(
    build-essential cmake ninja-build pkg-config git curl ca-certificates
    libyaml-cpp-dev libdrm-dev
    libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev
    gstreamer1.0-tools gstreamer1.0-plugins-base gstreamer1.0-plugins-good
    gstreamer1.0-plugins-bad gstreamer1.0-rtsp gstreamer1.0-x
)
MISSING=()
for p in "${PKGS[@]}"; do dpkg -s "$p" >/dev/null 2>&1 || MISSING+=("$p"); done
if [ ${#MISSING[@]} -eq 0 ]; then
    skip "đủ ${#PKGS[@]} gói"
else
    echo "    cần cài: ${MISSING[*]}"
    sudo apt-get update
    sudo apt-get install -y "${MISSING[@]}"
fi

# ---------- 2. Nhóm video + render ----------
step "2/9 Quyền dùng RGA / dma-buf / NPU"
NEED_GROUPS=()
for g in video render; do
    getent group "$g" >/dev/null || continue
    id -nG "$USER" | tr ' ' '\n' | grep -qx "$g" || NEED_GROUPS+=("$g")
done
if [ ${#NEED_GROUPS[@]} -eq 0 ]; then
    skip "$USER đã ở nhóm video, render"
else
    sudo usermod -aG "$(IFS=,; echo "${NEED_GROUPS[*]}")" "$USER"
    echo "    đã thêm $USER vào: ${NEED_GROUPS[*]} → ĐĂNG XUẤT / ĐĂNG NHẬP LẠI (hoặc khởi động lại) cho có hiệu lực"
fi

# ---------- 3. MPP ----------
step "3/9 MPP (build từ mã nguồn, vài phút)"
# Đã cài thì thôi (muốn build lại bản khác: xoá $PREFIX/lib/pkgconfig/rockchip_mpp.pc rồi chạy lại)
if [ -f "$PREFIX/lib/pkgconfig/rockchip_mpp.pc" ]; then
    skip "MPP $(cut -c1-7 "$PREFIX/.mpp_commit" 2>/dev/null || true)"
else
    checkout "$MPP_REPO" "$MPP_COMMIT" "$RK_DIR/src/mpp"
    cmake -S "$RK_DIR/src/mpp" -B "$RK_DIR/src/mpp/b" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DRKPLATFORM=ON -DHAVE_DRM=ON -DBUILD_TEST=OFF
    cmake --build "$RK_DIR/src/mpp/b"
    cmake --install "$RK_DIR/src/mpp/b"
    echo "$MPP_COMMIT" > "$PREFIX/.mpp_commit"
fi

# ---------- 4. librga ----------
step "4/9 librga $RGA_VERSION"
if echo "$RGA_SO_SHA256  $PREFIX/lib/librga.so" | sha256sum -c --quiet - 2>/dev/null &&
   [ -f "$PREFIX/lib/pkgconfig/librga.pc" ]; then
    skip "librga $RGA_VERSION"
else
    checkout "$RGA_REPO" "$RGA_COMMIT" "$RK_DIR/src/librga"
    echo "$RGA_SO_SHA256  $RK_DIR/src/librga/libs/Linux/gcc-aarch64/librga.so" | sha256sum -c --quiet - ||
        die "librga.so trong repo khác bản đã thử"
    cp "$RK_DIR/src/librga/libs/Linux/gcc-aarch64/librga."{so,a} "$PREFIX/lib/"
    mkdir -p "$PREFIX/include/rga"
    cp "$RK_DIR/src/librga/include/"*.h* "$PREFIX/include/rga/"
    cat > "$PREFIX/lib/pkgconfig/librga.pc" <<EOF
prefix=$PREFIX
libdir=\${prefix}/lib
includedir=\${prefix}/include
Name: librga
Description: Rockchip RGA 2D acceleration
Version: $RGA_VERSION
Libs: -L\${libdir} -lrga
Cflags: -I\${includedir}/rga
EOF
fi

# ---------- 5. librknnrt ----------
step "5/9 RKNN runtime $RKNN_VERSION (NPU)"
mkdir -p "$PREFIX/lib/rknn"
if echo "$RKNN_SO_SHA256  $PREFIX/lib/rknn/librknnrt.so" | sha256sum -c --quiet - 2>/dev/null &&
   echo "$RKNN_H_SHA256  $PREFIX/include/rknn_api.h" | sha256sum -c --quiet - 2>/dev/null; then
    skip "librknnrt $RKNN_VERSION"
else
    fetch "$RKNN_BASE/aarch64/librknnrt.so" "$PREFIX/lib/rknn/librknnrt.so" "$RKNN_SO_SHA256"
    fetch "$RKNN_BASE/include/rknn_api.h" "$PREFIX/include/rknn_api.h" "$RKNN_H_SHA256"
fi

# ---------- 6. mediamtx ----------
step "6/9 mediamtx $MTX_VERSION"
MTX_DIR="$RK_DIR/mediamtx"
if [ -x "$MTX_DIR/mediamtx" ] && [ "$("$MTX_DIR/mediamtx" --version 2>/dev/null)" = "v$MTX_VERSION" ]; then
    skip "mediamtx v$MTX_VERSION"
else
    mkdir -p "$RK_DIR/dl/mediamtx" "$MTX_DIR"
    fetch "$MTX_URL" "$RK_DIR/dl/mediamtx/$MTX_TAR" "$MTX_SHA256"
    # Giữ mediamtx.yml đang có (có thể đã chỉnh tay), chỉ thay chương trình
    if [ -f "$MTX_DIR/mediamtx.yml" ]; then
        tar -xzf "$RK_DIR/dl/mediamtx/$MTX_TAR" -C "$MTX_DIR" mediamtx LICENSE
    else
        tar -xzf "$RK_DIR/dl/mediamtx/$MTX_TAR" -C "$MTX_DIR"
        cp "$MTX_DIR/mediamtx.yml" "$MTX_DIR/mediamtx.yml.orig"
        # Chỉ cần RTSP (nhận luồng) + WebRTC (xem trên web): tắt các giao thức còn lại cho nhẹ
        sed -i -E 's/^(rtmp|hls|srt|moq): true$/\1: false/' "$MTX_DIR/mediamtx.yml"
    fi
fi

# ---------- 7. Model mẫu ----------
step "7/9 Model"
if [ -f "$APP_DIR/models/models.yaml" ]; then
    skip "models/models.yaml"
elif [ -f "$DEMO_MODEL" ] && [ -f "$DEMO_LABELS" ]; then
    mkdir -p "$APP_DIR/models"
    cp "$DEMO_MODEL" "$APP_DIR/models/coco.rknn"
    cp "$DEMO_LABELS" "$APP_DIR/models/coco.txt"
    cat > "$APP_DIR/models/models.yaml" <<'EOF'
models:
  - name: coco
    type: yolov5
    path: coco.rknn
    labels: coco.txt
    conf: 0.4
    nms: 0.3
    classes: [person]
EOF
    echo "    đã chép YOLOv5s COCO từ $DEMO_MODEL (chỉ giữ lớp person, đổi trên web)"
else
    echo "    không có model mẫu trên máy: thêm file .rknn ở thẻ Cài đặt → Model sau khi chạy"
fi

# ---------- 8. Cấu hình camera ----------
step "8/9 config/cameras.yaml"
if [ -f "$APP_DIR/config/cameras.yaml" ]; then
    skip "config/cameras.yaml (không ghi đè)"
else
    cp "$APP_DIR/config/cameras.example.yaml" "$APP_DIR/config/cameras.yaml"
    [ -f "$APP_DIR/models/models.yaml" ] || sed -i '/^    model: coco/d' "$APP_DIR/config/cameras.yaml"
    echo "    đã tạo từ cameras.example.yaml → sửa url / username / password (hoặc sửa trên web)"
fi
chmod 600 "$APP_DIR/config/cameras.yaml"   # file có mật khẩu camera: chỉ user này đọc được

# ---------- 9. Build ----------
step "9/9 Build cam_manager"
# Thư mục build đã có thì giữ nguyên cấu hình cũ (Debug / Release do người dùng chọn)
[ -f "$APP_DIR/build/CMakeCache.txt" ] ||
    cmake -S "$APP_DIR" -B "$APP_DIR/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$APP_DIR/build" --target cam_manager

# ---------- Xong ----------
step "Xong"
cat <<EOF
    Chạy:      $APP_DIR/start.sh
    Web:       http://$(hostname -I 2>/dev/null | awk '{print $1}'):8080/
    Tuỳ chọn:  $APP_DIR/setup_npu_freq.sh   (cho đổi xung nhịp NPU trên web, cần sudo, chạy 1 lần)
EOF
[ ${#NEED_GROUPS[@]} -eq 0 ] || echo "    NHỚ: đăng xuất / đăng nhập lại trước khi chạy (vừa thêm nhóm ${NEED_GROUPS[*]})"
