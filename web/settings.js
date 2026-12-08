// Thẻ Cài đặt: danh sách camera (thêm / sửa / bật / tắt) + quản lý model.
// Bảng chỉ dựng lại khi dữ liệu đổi, không phải mỗi giây (tránh mất cú nhấp chuột).

let camKey = '';
let modelKey = '';
let npuKey = '';
let settingsTab = '';    // thẻ lần vẽ trước: vừa mở thẻ Cài đặt thì đọc lại nơi lưu sự kiện

// Tên cột lấy từ <th> của bảng: điện thoại hiện bảng dạng thẻ, mỗi ô ghi "Tên cột: giá trị"
function headers(tbody) {
  return [...tbody.closest('table').querySelectorAll('th')].map((th) => th.textContent);
}

function button(text, cls, onclick) {
  const b = document.createElement('button');
  b.className = cls;
  b.textContent = text;
  b.onclick = onclick;
  return b;
}

function renderSettings(tab) {
  const opened = tab === 'settings' && settingsTab !== 'settings';
  settingsTab = tab;
  if (tab !== 'settings') return;
  if (opened) loadStorage();

  // ---------- Bảng camera (bỏ số đo, chỉ cấu hình + trạng thái) ----------
  const cams = state.cameras.map((c) => ({ ...c, stats: undefined }));
  if (JSON.stringify(cams) !== camKey) {
    camKey = JSON.stringify(cams);
    const rows = $('camRows');
    const heads = headers(rows);
    rows.replaceChildren();
    for (const c of state.cameras) {
      const tr = document.createElement('tr');
      const status = c.running ? 'đang chạy' : c.error ? `lỗi: ${c.error}` : 'tắt';
      const stream = c.stream.enabled ? `${c.stream.width}x${c.stream.height}@${c.stream.fps}` : 'không';
      [c.name, c.url, c.model || '—', stream, status].forEach((v, i) => {
        const td = document.createElement('td');
        td.textContent = v;
        td.dataset.label = heads[i];
        if (i === 1) td.className = 'path';
        tr.appendChild(td);
      });
      const td = document.createElement('td');
      td.className = 'nowrap';
      td.appendChild(button('Sửa', 'small', () => openCamera(c.name)));
      const path = `/api/cameras/${encodeURIComponent(c.name)}/`;
      if (c.running) td.append(' ', button('Tắt', 'small', () => act('POST', path + 'disable')));
      else if (c.type === 'rtsp') td.append(' ', button('Bật', 'small', () => act('POST', path + 'enable')));
      tr.appendChild(td);
      rows.appendChild(tr);
    }
  }

  // ---------- Bảng model ----------
  if (JSON.stringify([state.models, state.types]) !== modelKey) {
    modelKey = JSON.stringify([state.models, state.types]);
    renderModels();
  }

  // ---------- Xung nhịp NPU ----------
  if (JSON.stringify(state.npu) !== npuKey) {
    npuKey = JSON.stringify(state.npu);
    const sel = $('formNpu').elements.namedItem('mhz');
    const top = state.npu.freqs[state.npu.freqs.length - 1];
    sel.replaceChildren(new Option('Tự động', '0'),
                        ...state.npu.freqs.map((f) => new Option(`${f} MHz${f === top ? ' (cao nhất)' : ''}`, f)));
    sel.value = String(state.npu.mhz);
    $('formNpu').hidden = state.npu.freqs.length === 0;
    if (!state.npu.freqs.length) $('npuError').textContent = 'Máy này không có NPU devfreq';
  }
}

renderers.push(renderSettings);

// ---------- Form camera (hộp thoại, mở từ thẻ Trực tiếp hoặc Cài đặt) ----------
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
  const heads = headers(rows);
  rows.replaceChildren();
  for (const m of state.models) {
    const tr = document.createElement('tr');
    const cells = [m.name, m.type, m.path + (m.labels ? ` + ${m.labels}` : ''), `conf ${m.conf}%  nms ${m.nms}%` +
                   (m.classes.length ? `  lớp: ${m.classes.join(', ')}` : '')];
    cells.forEach((v, i) => {
      const td = document.createElement('td');
      td.textContent = v;
      td.dataset.label = heads[i];
      if (i === 2) td.className = 'path';
      tr.appendChild(td);
    });
    const td = document.createElement('td');
    td.className = 'nowrap';
    td.appendChild(button('Sửa', 'small', () => editModel(m)));
    if (m.used) {
      const note = document.createElement('span');
      note.textContent = ' đang dùng';
      note.className = 'muted';
      td.appendChild(note);
    } else {
      td.append(' ', button('Bỏ', 'small danger', async () => {
        if (!confirm(`Bỏ model ${m.name}?`)) return;
        try {
          await api('DELETE', `/api/models/${encodeURIComponent(m.name)}`);
          await refresh();
        } catch (err) {
          $('modelError').textContent = err.message;
        }
      }));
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

$('modelNew').onclick = () => editModel(null);

// ---------- Lưu trữ sự kiện ----------
// Chỉ điền form khi vừa mở thẻ / vừa lưu (không ghi đè lúc đang gõ)
async function loadStorage() {
  try {
    const s = await api('GET', '/api/storage');
    const f = $('formStorage');
    const sel = f.elements.namedItem('dir');
    const opts = s.mounts.map((m) => new Option(
      `${m.kind} · ${m.mount} · còn ${m.freeGb.toFixed(1)} / ${m.totalGb.toFixed(1)} GB`, m.dir));
    // Ổ đang chọn không còn gắn: vẫn hiện để người dùng thấy
    if (!s.mounts.some((m) => m.dir === s.status.dir)) opts.push(new Option(`(không thấy ổ) ${s.status.dir}`, s.status.dir));
    sel.replaceChildren(...opts);
    sel.value = s.status.dir;
    f.elements.namedItem('keep_days').value = s.status.keepDays;
    f.elements.namedItem('max_mb').value = s.status.maxMb;
    $('storageInfo').textContent = `Đang lưu ở ${s.status.dir} · đã dùng ${s.status.usedMb} MB`;
    $('storageError').textContent = s.status.error || '';
  } catch (err) {
    $('storageError').textContent = 'không đọc được nơi lưu: ' + err.message;
  }
}

$('formStorage').onsubmit = async (e) => {
  e.preventDefault();
  $('storageError').textContent = 'Đang lưu...';
  try {
    await api('POST', '/api/storage', new FormData(e.target));
    await loadStorage();
    $('storageInfo').textContent = 'Đã lưu · ' + $('storageInfo').textContent;
  } catch (err) {
    $('storageError').textContent = err.message;
  }
};

$('formNpu').onsubmit = async (e) => {
  e.preventDefault();
  const mhz = e.target.elements.namedItem('mhz').value;
  $('npuError').textContent = 'Đang đặt...';
  try {
    await api('POST', '/api/npu', new FormData(e.target));
    $('npuError').textContent = mhz === '0' ? 'Đã về tự động' : `Đã đặt ${mhz} MHz`;
    refresh();
  } catch (err) {
    $('npuError').textContent = err.message;
  }
};

$('formModel').onsubmit = async (e) => {
  e.preventDefault();
  const btn = $('modelUpload');
  btn.disabled = true;
  $('modelError').textContent = 'Đang tải lên và nạp thử lên NPU...';
  try {
    const editing = e.target.elements.namedItem('original').value;
    await api('POST', '/api/models', new FormData(e.target));
    await refresh();
    editModel(null);
    $('modelError').textContent = editing ? `Đã lưu model ${editing}` : 'Đã thêm model';
  } catch (err) {
    $('modelError').textContent = err.message;
  } finally {
    btn.disabled = false;
  }
};
