#!/usr/bin/env bash
# =============================================================================
# setup_npu_freq.sh - Cho nhóm video đổi xung nhịp NPU (min_freq / max_freq)
#
# Cần cho khung "NPU" trong thẻ Cài đặt của web: hai file này mặc định chỉ root
# ghi được. Script tạo luật udev (tự áp dụng mỗi lần bật máy) và áp dụng ngay,
# chương trình vẫn chạy bằng quyền thường. Chạy lại nhiều lần cũng không sao.
#
#   ./setup_npu_freq.sh      (sẽ hỏi mật khẩu sudo)
# =============================================================================
set -euo pipefail

RULE=/etc/udev/rules.d/99-npu-freq.rules

if ! ls /sys/class/devfreq/*.npu >/dev/null 2>&1; then
    echo "Máy này không có NPU trong /sys/class/devfreq, không cần cài." >&2
    exit 1
fi

# 1. Luật udev
sudo tee "$RULE" >/dev/null <<'EOF'
# cam-manager: cho nhóm video đổi xung nhịp NPU (min_freq / max_freq)
SUBSYSTEM=="devfreq", KERNEL=="*.npu", RUN+="/bin/chgrp video /sys%p/min_freq /sys%p/max_freq", RUN+="/bin/chmod g+w /sys%p/min_freq /sys%p/max_freq"
EOF
echo "Đã ghi $RULE"

# 2. Áp dụng ngay, không cần khởi động lại máy
sudo udevadm trigger --subsystem-match=devfreq --action=add
sudo udevadm settle

# 3. Kiểm tra: phải thấy -rw-rw-r-- root video
ls -l /sys/class/devfreq/*.npu/min_freq /sys/class/devfreq/*.npu/max_freq
ok=1
for f in /sys/class/devfreq/*.npu/min_freq /sys/class/devfreq/*.npu/max_freq; do
    [ "$(stat -c %G "$f")" = video ] || ok=0
done
if [ "$ok" = 1 ]; then
    echo "OK: nhóm video đã ghi được xung nhịp NPU"
else
    echo "LỖI: quyền chưa đổi, xem lại $RULE" >&2
    exit 1
fi

if ! id -nG | grep -qw video; then
    echo "Lưu ý: user $(id -un) chưa ở nhóm video → chạy: sudo usermod -aG video $(id -un), rồi đăng nhập lại"
fi
