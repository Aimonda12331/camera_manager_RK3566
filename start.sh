#!/bin/bash
# Chạy mediamtx (nếu chưa chạy) rồi chạy cam_manager. Ctrl+C dừng cả hai.

APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"   # clone về thư mục tên khác vẫn chạy

cd ~/rockchip/mediamtx || exit 1

# mediamtx chạy nền; nếu đã có sẵn thì không mở thêm (tránh lỗi cổng đã dùng)
if ! pgrep -x mediamtx > /dev/null; then
    ./mediamtx mediamtx.yml > /tmp/mediamtx.log 2>&1 &
    MTX_PID=$!
    sleep 1
fi

# Khi script kết thúc (Ctrl+C, đóng terminal) thì tắt luôn mediamtx do script mở
trap '[ -n "$MTX_PID" ] && kill $MTX_PID' EXIT

"$APP_DIR/build/cam_manager"