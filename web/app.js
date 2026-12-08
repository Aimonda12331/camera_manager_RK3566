// Giao diện cam-manager: đọc /api/state mỗi giây, log qua SSE, form gửi FormData.
// Mọi chữ lấy từ server đều gán bằng textContent (không chèn HTML).

const $ = (id) => document.getElementById(id);
let state = null;
const tiles = new Map();   // tên camera → { el, key }

// ---------- Gọi API ----------
async function api(method, url, body) {
  const res = await fetch(url, { method, body });
  const data = await res.json().catch(() => ({ error: 'server trả lời không hợp lệ' }));
  if (!res.ok) throw new Error(data.error || res.statusText);
  return data;
}

async function refresh() {
  try {
    state = await api('GET', '/api/state');
    render();
  } catch (e) {
    $('summary').textContent = 'mất kết nối tới cam_manager';
  }
}

// ---------- Vẽ lưới camera ----------
function videoUrl(name) {
  return `${location.protocol}//${location.hostname}:8889/${encodeURIComponent(name)}/` +
         '?controls=false&muted=true&autoplay=true&playsinline=true';
}

function makeTile(c) {
  const el = document.createElement('div');
  el.className = 'tile';
  const video = document.createElement('div');
  video.className = 'video';
  if (c.stream.enabled) {
    const f = document.createElement('iframe');
    f.src = videoUrl(c.name);
    f.allow = 'autoplay';
    video.appendChild(f);
  } else {
    video.textContent = 'Camera không bật phát lại';
  }
  const bar = document.createElement('div');
  bar.className = 'bar';
  const dot = document.createElement('span');
  dot.className = 'dot';
  const title = document.createElement('strong');
  title.textContent = c.name;
  const grow = document.createElement('span');
  grow.className = 'grow';
  const edit = document.createElement('button');
  edit.className = 'small';
  edit.textContent = 'Sửa';
  edit.onclick = () => openCamera(c.name);
  const off = document.createElement('button');
  off.className = 'small';
  off.textContent = 'Tắt';
  off.onclick = () => act('POST', `/api/cameras/${encodeURIComponent(c.name)}/disable`);
  bar.append(dot, title, grow, edit, off);
  const stats = document.createElement('div');
  stats.className = 'stats';
  el.append(video, bar, stats);
  return el;
}

function render() {
  const running = state.cameras.filter((c) => c.running);
  const box = $('videos');

  // Chỉ dựng lại ô khi camera đổi cấu hình phát (tránh tải lại video mỗi giây)
  for (const [name, t] of tiles) {
    const c = running.find((x) => x.name === name);
    if (!c || t.key !== tileKey(c)) { t.el.remove(); tiles.delete(name); }
  }
  for (const c of running) {
    if (!tiles.has(c.name)) {
      const el = makeTile(c);
      tiles.set(c.name, { el, key: tileKey(c) });
    }
  }
  // Giữ đúng thứ tự trong cấu hình. Chỉ gắn lại khi danh sách ô đổi:
  // gỡ rồi gắn lại một iframe làm video tải lại từ đầu.
  const want = running.map((c) => tiles.get(c.name).el);
  const shown = [...box.children];
  if (want.length !== shown.length || want.some((el, i) => el !== shown[i])) {
    box.replaceChildren(...want);
    if (running.length === 0) {
      const empty = document.createElement('div');
      empty.className = 'empty';
      empty.textContent = 'Chưa có camera nào chạy';
      box.appendChild(empty);
    }
  }

  for (const c of running) {
    const el = tiles.get(c.name).el;
    const s = c.stats;
    const dot = el.querySelector('.dot');
    const line = el.querySelector('.stats');
    if (!s) { dot.className = 'dot'; line.textContent = 'đang khởi động...'; continue; }
    dot.className = 'dot ' + (s.online ? 'on' : 'off');
    // 3 cụm, mỗi cụm không bị ngắt giữa chừng: hẹp thì cả cụm xuống dòng
    const parts = [`${s.online ? 'online' : 'OFFLINE'} dec ${s.dec} fps drop ${s.drop} q ${s.q}`];
    if (s.hasNpu) parts.push(`NPU ${s.npuFps}/s ${s.npuMs} ms thấy: ${s.seen}`);
    if (s.hasStream) parts.push(`out ${s.outFps} fps ${s.outKbit} kbit/s${s.streaming ? '' : ' (chưa nối mediamtx)'}`);
    line.replaceChildren(...parts.map((p) => {
      const span = document.createElement('span');
      span.textContent = p;
      span.title = p;   // bị cắt "…" thì rê chuột xem đủ
      return span;
    }));
  }

  // Thanh dưới: nút thêm (ẩn khi đủ), các camera đang tắt / lỗi
  $('btnAdd').hidden = running.length >= state.maxRunning;
  const stopped = $('stopped');
  stopped.replaceChildren();
  for (const c of state.cameras.filter((x) => !x.running)) {
    const chip = document.createElement('span');
    chip.className = 'chip';
    chip.title = c.error || '';
    chip.textContent = c.name + (c.error ? ` (${c.error})` : ' (tắt)');
    if (c.type === 'rtsp') {
      const on = document.createElement('button');
      on.className = 'small';
      on.textContent = 'Bật';
      on.onclick = () => act('POST', `/api/cameras/${encodeURIComponent(c.name)}/enable`);
      const edit = document.createElement('button');
      edit.className = 'small';
      edit.textContent = 'Sửa';
      edit.onclick = () => openCamera(c.name);
      chip.append(on, edit);
    }
    stopped.appendChild(chip);
  }

  const npu = running.reduce((a, c) => a + (c.stats && c.stats.hasNpu ? c.stats.npuFps : 0), 0);
  $('summary').textContent = `${running.length}/${state.maxRunning} camera đang chạy · NPU tổng ${npu} lần/giây`;

  // Bộ lọc log theo camera
  const filter = $('logFilter');
  const names = state.cameras.map((c) => c.name);
  const have = [...filter.options].slice(1).map((o) => o.value);
  if (names.join() !== have.join()) {
    const cur = filter.value;
    filter.replaceChildren(new Option('Tất cả', ''), ...names.map((n) => new Option(n, n)));
    filter.value = names.includes(cur) ? cur : '';
    applyFilter();
  }
}

function tileKey(c) {
  return JSON.stringify([c.stream, c.model, c.url, c.codec]);
}

async function act(method, url, body) {
  try {
    await api(method, url, body);
  } catch (e) {
    alert(e.message);
  }
  refresh();
}

// ---------- Khung log (Server-Sent Events) ----------
function addLog(e) {
  const div = document.createElement('div');
  const m = /^\[([^\]]+)\]/.exec(e.text);
  div.dataset.cam = m ? m[1] : '';
  if (e.error) div.className = 'err';
  else if (e.text.includes('phát hiện')) div.className = 'hit';
  const t = document.createElement('span');
  t.className = 't';
  t.textContent = e.time;
  div.append(t, document.createTextNode(e.text));
  const box = $('logLines');
  const atBottom = box.scrollTop + box.clientHeight >= box.scrollHeight - 20;
  box.appendChild(div);
  while (box.children.length > 300) box.firstChild.remove();
  div.hidden = !!$('logFilter').value && div.dataset.cam !== $('logFilter').value;
  if (atBottom) box.scrollTop = box.scrollHeight;
}

function applyFilter() {
  const v = $('logFilter').value;
  for (const d of $('logLines').children) d.hidden = !!v && d.dataset.cam !== v;
}

$('logFilter').onchange = applyFilter;
const events = new EventSource('/api/events');
events.onmessage = (m) => addLog(JSON.parse(m.data));

// ---------- Form camera ----------
function fillModelSelect(sel, current) {
  sel.replaceChildren(new Option('(không nhận diện)', ''), ...state.models.map((m) => new Option(m.name, m.name)));
  sel.value = current || '';
}

function openCamera(name) {
  const f = $('formCam');
  f.reset();
  $('camError').textContent = '';
  const c = name ? state.cameras.find((x) => x.name === name) : null;
  $('camTitle').textContent = c ? `Sửa camera ${c.name}` : 'Thêm camera';
  $('camDelete').hidden = !c;
  f.original.value = c ? c.name : '';
  fillModelSelect(f.model, c ? c.model : (state.models[0] || {}).name);
  f.password.placeholder = c && (c.hasPassword || c.passwordEnv) ? 'để trống = giữ mật khẩu cũ' : '';
  if (c) {
    f.elements.namedItem('name').value = c.name;   // f.name là tên của chính form, không phải ô 'name'
    f.url.value = c.url;
    f.username.value = c.username;
    f.codec.value = c.codec;
    f.latency_ms.value = c.latencyMs;
    f.stream.checked = c.stream.enabled;
    f.stream_width.value = c.stream.width;
    f.stream_height.value = c.stream.height;
    f.stream_fps.value = c.stream.fps;
    f.bitrate_kbps.value = c.stream.bitrateKbps;
    f.enabled.checked = c.enabled;
  }
  $('streamRow').hidden = !f.stream.checked;
  $('dlgCam').showModal();
}

$('formCam').stream.onchange = (e) => { $('streamRow').hidden = !e.target.checked; };
$('btnAdd').onclick = () => openCamera(null);
$('camCancel').onclick = () => $('dlgCam').close();

$('formCam').onsubmit = async (e) => {
  e.preventDefault();
  const f = e.target;
  if (!f.url.value.startsWith('rtsp://')) { $('camError').textContent = 'URL phải bắt đầu bằng rtsp://'; return; }
  if (f.url.value.includes('@')) { $('camError').textContent = 'Không ghi tài khoản trong URL, dùng ô Tài khoản / Mật khẩu'; return; }
  $('camError').textContent = 'Đang lưu...';
  try {
    await api('POST', '/api/cameras', new FormData(f));
    $('dlgCam').close();
    refresh();
  } catch (err) {
    $('camError').textContent = err.message;
  }
};

$('camDelete').onclick = async () => {
  const name = $('formCam').original.value;
  if (!confirm(`Xoá camera ${name} khỏi cấu hình?`)) return;
  try {
    await api('DELETE', `/api/cameras/${encodeURIComponent(name)}`);
    $('dlgCam').close();
    refresh();
  } catch (err) {
    $('camError').textContent = err.message;
  }
};

for (const el of $('formCam').elements) el.addEventListener('input', () => { $('camError').textContent = ''; });

// ---------- Quản lý model ----------
function renderModels() {
  const rows = $('modelRows');
  rows.replaceChildren();
  for (const m of state.models) {
    const tr = document.createElement('tr');
    const cells = [m.name, m.type, m.path + (m.labels ? ` + ${m.labels}` : ''), `conf ${m.conf}%  nms ${m.nms}%` +
                   (m.classes.length ? `  lớp: ${m.classes.join(', ')}` : '')];
    cells.forEach((v, i) => {
      const td = document.createElement('td');
      td.textContent = v;
      if (i === 2) td.className = 'path';
      tr.appendChild(td);
    });
    const td = document.createElement('td');
    td.className = 'nowrap';
    const edit = document.createElement('button');
    edit.className = 'small';
    edit.textContent = 'Sửa';
    edit.onclick = () => editModel(m);
    td.appendChild(edit);
    if (m.used) {
      const note = document.createElement('span');
      note.textContent = ' đang dùng';
      note.className = 'muted';
      td.appendChild(note);
    } else {
      const del = document.createElement('button');
      del.className = 'small danger';
      del.textContent = 'Bỏ';
      del.onclick = async () => {
        if (!confirm(`Bỏ model ${m.name}?`)) return;
        try {
          await api('DELETE', `/api/models/${encodeURIComponent(m.name)}`);
          await refresh();
          renderModels();
        } catch (err) {
          $('modelError').textContent = err.message;
        }
      };
      td.append(' ', del);
    }
    tr.appendChild(td);
    rows.appendChild(tr);
  }
  const type = $('formModel').type;
  if (type.options.length !== state.types.length)
    type.replaceChildren(...state.types.map((t) => new Option(t, t)));
}

// Cùng một form cho thêm và sửa: có 'original' = đang sửa model đó (không đổi tên,
// không chọn file = giữ file cũ)
function editModel(m) {
  const f = $('formModel');
  const el = (n) => f.elements.namedItem(n);
  f.reset();
  el('original').value = m ? m.name : '';
  el('name').value = m ? m.name : '';
  el('name').readOnly = !!m;
  el('rknn').required = !m;
  if (m) {
    el('type').value = m.type;
    el('conf').value = m.conf / 100;
    el('nms').value = m.nms / 100;
    el('classes').value = m.classes.join(', ');
  }
  $('modelFormTitle').textContent = m ? `Sửa model ${m.name}` : 'Tải model mới';
  $('rknnLabel').textContent = m ? 'Thay file .rknn (trống = giữ)' : 'File .rknn';
  $('labelsLabel').textContent = m ? 'Thay file nhãn (trống = giữ)' : 'File nhãn (.txt)';
  $('modelUpload').textContent = m ? 'Lưu và nạp thử' : 'Tải lên và nạp thử';
  $('modelNew').hidden = !m;
  $('modelError').textContent = '';
  if (m) el('name').scrollIntoView({ block: 'nearest' });
}

$('btnModels').onclick = () => {
  renderModels();
  editModel(null);
  $('dlgModels').showModal();
};
$('modelNew').onclick = () => editModel(null);
$('modelClose').onclick = () => $('dlgModels').close();

$('formModel').onsubmit = async (e) => {
  e.preventDefault();
  const btn = $('modelUpload');
  btn.disabled = true;
  $('modelError').textContent = 'Đang tải lên và nạp thử lên NPU...';
  try {
    const editing = e.target.elements.namedItem('original').value;
    await api('POST', '/api/models', new FormData(e.target));
    await refresh();
    renderModels();
    editModel(null);
    $('modelError').textContent = editing ? `Đã lưu model ${editing}` : 'Đã thêm model';
  } catch (err) {
    $('modelError').textContent = err.message;
  } finally {
    btn.disabled = false;
  }
};

refresh();
setInterval(refresh, 1000);
