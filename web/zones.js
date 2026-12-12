// Thẻ Vùng: vẽ vùng cảnh báo (đa giác) đè lên video của camera, lưu vào cameras.yaml.
// Tọa độ gửi lên server là 0..1 theo ẢNH CAMERA. Video phát có thể có viền đen (letterbox)
// nếu tỉ lệ khác camera, nên đổi tọa độ qua vùng ảnh thật trong khung (contentRect).

let zCamName = '';       // camera đang xem
let zEdit = null;        // vùng đang vẽ: { index (-1 = mới), points: [[x,y]...] } hoặc null
let zDrag = -1;          // đỉnh đang kéo
let zRowsKey = '';       // tránh dựng lại bảng mỗi giây khi không có gì đổi
let zBusy = false;

function zCam() {
  return state && state.cameras.find((c) => c.name === zCamName);
}

// Vùng ảnh camera trong khung canvas (điểm ảnh CSS)
function contentRect(c, w, h) {
  const s = c && c.stats;
  if (!s || !s.srcW || !s.srcH) return { x: 0, y: 0, w, h };
  const k = Math.min(w / s.srcW, h / s.srcH);
  const rw = s.srcW * k, rh = s.srcH * k;
  return { x: (w - rw) / 2, y: (h - rh) / 2, w: rw, h: rh };
}

// ---------- Vẽ canvas ----------
function drawZones() {
  const cv = $('zCanvas');
  const w = cv.clientWidth, h = cv.clientHeight;
  const dpr = window.devicePixelRatio || 1;
  if (cv.width !== Math.round(w * dpr) || cv.height !== Math.round(h * dpr)) {
    cv.width = Math.round(w * dpr);
    cv.height = Math.round(h * dpr);
  }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, w, h);
  const c = zCam();
  if (!c) return;
  const r = contentRect(c, w, h);
  const px = ([x, y]) => [r.x + x * r.w, r.y + y * r.h];
  const alerts = (c.stats && c.stats.alerts) || [];

  const poly = (pts, stroke, fill, dash) => {
    if (!pts.length) return;
    g.beginPath();
    pts.forEach((p, i) => (i ? g.lineTo(...px(p)) : g.moveTo(...px(p))));
    if (pts.length > 2) g.closePath();
    g.setLineDash(dash ? [6, 4] : []);
    g.lineWidth = 2;
    g.strokeStyle = stroke;
    g.fillStyle = fill;
    if (pts.length > 2) g.fill();
    g.stroke();
    g.setLineDash([]);
  };

  // Vùng đã lưu (vùng đang sửa thì vẽ bản đang sửa thay vào)
  c.zones.forEach((z, i) => {
    if (zEdit && zEdit.index === i) return;
    const on = alerts.includes(z.name);
    poly(z.points, !z.enabled ? '#999' : on ? '#e01b24' : '#f5c211',
         on ? 'rgba(224,27,36,0.18)' : 'rgba(245,194,17,0.10)', !z.enabled);
    const [lx, ly] = px(z.points[0]);
    g.font = '600 13px system-ui, sans-serif';
    g.fillStyle = !z.enabled ? '#999' : on ? '#e01b24' : '#f5c211';
    g.fillText(z.name + (z.enabled ? '' : ' (tắt)'), lx + 4, ly - 6);
  });

  if (zEdit) {
    poly(zEdit.points, '#3584e4', 'rgba(53,132,228,0.18)', false);
    for (const p of zEdit.points) {
      const [x, y] = px(p);
      g.beginPath();
      g.arc(x, y, 6, 0, Math.PI * 2);
      g.fillStyle = '#fff';
      g.fill();
      g.lineWidth = 2;
      g.strokeStyle = '#3584e4';
      g.stroke();
    }
  }
}

// ---------- Bấm / kéo trên canvas ----------
function eventPoint(ev) {
  const cv = $('zCanvas');
  const b = cv.getBoundingClientRect();
  const r = contentRect(zCam(), b.width, b.height);
  const clamp = (v) => Math.min(1, Math.max(0, v));
  return { norm: [clamp((ev.clientX - b.left - r.x) / r.w), clamp((ev.clientY - b.top - r.y) / r.h)],
           px: [ev.clientX - b.left, ev.clientY - b.top], r };
}

$('zCanvas').addEventListener('pointerdown', (ev) => {
  if (!zEdit) return;
  const { norm, px, r } = eventPoint(ev);
  // Gần một đỉnh (≤ 14 px) thì kéo đỉnh đó, không thì thêm đỉnh mới
  zDrag = zEdit.points.findIndex(([x, y]) => Math.hypot(r.x + x * r.w - px[0], r.y + y * r.h - px[1]) <= 14);
  if (zDrag < 0) {
    if (zEdit.points.length >= 32) { $('zError').textContent = 'tối đa 32 điểm'; return; }
    zEdit.points.push(norm);
    zDrag = zEdit.points.length - 1;
  }
  $('zCanvas').setPointerCapture(ev.pointerId);
  drawZones();
});
$('zCanvas').addEventListener('pointermove', (ev) => {
  if (!zEdit || zDrag < 0) return;
  zEdit.points[zDrag] = eventPoint(ev).norm;
  drawZones();
});
for (const t of ['pointerup', 'pointercancel']) $('zCanvas').addEventListener(t, () => { zDrag = -1; });
new ResizeObserver(drawZones).observe($('zCanvas'));

// ---------- Lưu: gửi cả danh sách vùng của camera ----------
async function saveZones(zones) {
  if (zBusy) return false;
  zBusy = true;
  $('zError').textContent = '';
  try {
    const body = JSON.stringify({
      zones_only: $('zOnly').checked,
      zones: zones.map((z) => ({ name: z.name, enabled: z.enabled, rule: z.rule, classes: z.classes, points: z.points })),
    });
    await api('POST', `/api/cameras/${encodeURIComponent(zCamName)}/zones`, body);
    await refresh();
    return true;
  } catch (e) {
    $('zError').textContent = e.message;
    return false;
  } finally {
    zBusy = false;
  }
}

function startEdit(index) {
  const c = zCam();
  if (!c) return;
  const z = index >= 0 ? c.zones[index] : null;
  zEdit = { index, points: z ? z.points.map((p) => [...p]) : [] };
  $('zName').value = z ? z.name : '';
  $('zClasses').value = z ? z.classes.join(', ') : '';
  $('zRule').value = z ? z.rule : 'touch';
  $('zDraw').hidden = false;
  $('zNew').disabled = true;
  $('zError').textContent = '';
  zRowsKey = '';
  drawZones();
}

function stopEdit() {
  zEdit = null;
  $('zDraw').hidden = true;
  $('zNew').disabled = false;
  zRowsKey = '';
  drawZones();
}

$('zNew').onclick = () => startEdit(-1);
$('zCancel').onclick = stopEdit;
$('zUndo').onclick = () => { if (zEdit) { zEdit.points.pop(); drawZones(); } };
$('zSave').onclick = async () => {
  const c = zCam();
  if (!c || !zEdit) return;
  const name = $('zName').value.trim();
  if (!name) { $('zError').textContent = 'nhập tên vùng'; return; }
  if (zEdit.points.length < 3) { $('zError').textContent = 'cần ít nhất 3 điểm'; return; }
  const zone = {
    name,
    enabled: zEdit.index >= 0 ? c.zones[zEdit.index].enabled : true,
    rule: $('zRule').value,
    classes: $('zClasses').value.split(',').map((s) => s.trim()).filter(Boolean),
    points: zEdit.points.map(([x, y]) => [Math.round(x * 1e4) / 1e4, Math.round(y * 1e4) / 1e4]),
  };
  const zones = [...c.zones];
  if (zEdit.index >= 0) zones[zEdit.index] = zone;
  else zones.push(zone);
  if (await saveZones(zones)) stopEdit();
};

const kRuleText = { touch: 'chạm vùng', foot: 'chân', center: 'tâm khung' };

// Ô "chỉ trong vùng": lưu ngay cùng danh sách vùng hiện có (lỗi thì trả ô về như cũ)
$('zOnly').onchange = async () => {
  const c = zCam();
  if (c && !(await saveZones(c.zones))) $('zOnly').checked = c.zonesOnly;
};

$('zCam').onchange = () => {
  zCamName = $('zCam').value;
  stopEdit();
  renderZones(currentTab());
};

// ---------- Mỗi giây ----------
function renderZones(tab) {
  const video = $('zVideo');
  if (tab !== 'zones') {   // thẻ ẩn: gỡ video cho đỡ tải
    if (video.src) video.removeAttribute('src');
    return;
  }
  setOptions($('zCam'), state.cameras.map((c) => c.name), null);
  if ($('zCam').value !== zCamName) {
    zCamName = $('zCam').value;
    stopEdit();
  }
  const c = zCam();
  if (!c) return;

  // Video: luồng phát lại (đã vẽ khung + vùng). Khung giữ tỉ lệ video phát để canvas khớp hình.
  const live = c.running && c.stream.enabled;
  const ratio = c.stream.enabled ? `${c.stream.width} / ${c.stream.height}`
    : c.stats && c.stats.srcW ? `${c.stats.srcW} / ${c.stats.srcH}` : '16 / 9';
  if ($('zStage').style.aspectRatio !== ratio) $('zStage').style.aspectRatio = ratio;
  const want = live ? videoUrl(c.name) : '';
  if ((video.getAttribute('src') || '') !== want) {
    if (want) video.src = want;
    else video.removeAttribute('src');
  }
  video.hidden = !live;
  $('zNoVideo').hidden = live;
  $('zNoVideo').textContent = !c.running ? 'Camera đang tắt: vẫn vẽ được, nhưng không có hình để canh.'
    : 'Camera chưa bật "Phát lại lên web" (thẻ Cài đặt): vẫn vẽ được, nhưng không có hình để canh.';

  drawZones();
  if (!zBusy) $('zOnly').checked = c.zonesOnly;

  // Bảng vùng
  const alerts = (c.stats && c.stats.alerts) || [];
  const key = JSON.stringify([c.name, c.zones, alerts, !!zEdit]);
  if (key === zRowsKey) return;
  zRowsKey = key;
  const heads = ['Tên', 'Lớp', 'Kiểu', 'Số điểm', 'Trạng thái'];
  $('zRows').replaceChildren(...c.zones.map((z, i) => {
    const tr = document.createElement('tr');
    const status = !z.enabled ? 'tắt' : alerts.includes(z.name) ? 'CÓ VẬT THỂ' : 'trống';
    [z.name, z.classes.join(', ') || 'mọi lớp', kRuleText[z.rule] || z.rule, String(z.points.length), status].forEach((v, k) => {
      const td = document.createElement('td');
      td.textContent = v;
      td.dataset.label = heads[k];
      if (k === 4 && status === 'CÓ VẬT THỂ') td.className = 'zone';
      tr.appendChild(td);
    });
    const td = document.createElement('td');
    td.className = 'nowrap';
    const btn = (text, fn, cls) => {
      const b = document.createElement('button');
      b.className = 'small' + (cls ? ' ' + cls : '');
      b.textContent = text;
      b.disabled = !!zEdit;
      b.onclick = fn;
      td.appendChild(b);
      td.append(' ');
    };
    btn('Sửa', () => startEdit(i));
    btn(z.enabled ? 'Tắt' : 'Bật', () => saveZones(c.zones.map((x, j) => (j === i ? { ...x, enabled: !x.enabled } : x))));
    btn('Xoá', () => { if (confirm(`Xoá vùng ${z.name}?`)) saveZones(c.zones.filter((_, j) => j !== i)); }, 'danger');
    tr.appendChild(td);
    return tr;
  }));
  if (!c.zones.length) {
    const tr = document.createElement('tr');
    const td = document.createElement('td');
    td.colSpan = 6;
    td.className = 'muted';
    td.textContent = 'Camera này chưa có vùng nào. Bấm "+ Vẽ vùng mới".';
    tr.appendChild(td);
    $('zRows').replaceChildren(tr);
  }
}

renderers.push(renderZones);
