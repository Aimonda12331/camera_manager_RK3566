// Thẻ Trực tiếp: lưới video (1 camera = toàn vùng, 2 = chia đôi) + khung log.

const tiles = new Map();   // tên camera → { el, key }

function videoUrl(name) {
  return `${location.protocol}//${location.hostname}:8889/${encodeURIComponent(name)}/` +
         '?controls=false&muted=true&autoplay=true&playsinline=true';
}

function tileKey(c) {
  return JSON.stringify([c.stream, c.model, c.url, c.codec]);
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
  const alert = document.createElement('span');
  alert.className = 'alert';
  alert.hidden = true;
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
  bar.append(dot, title, alert, grow, edit, off);
  const stats = document.createElement('div');
  stats.className = 'stats';
  el.append(video, bar, stats);
  return el;
}

function renderLive(tab) {
  const box = $('videos');
  // Thẻ đang ẩn: gỡ hết video, trình duyệt và mediamtx khỏi phải tải
  if (tab !== 'live') {
    if (tiles.size) { box.replaceChildren(); tiles.clear(); }
    return;
  }
  const running = state.cameras.filter((c) => c.running);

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
    // Cảnh báo vùng: nhãn đỏ cạnh tên camera, viền ô đỏ
    const alert = el.querySelector('.alert');
    const alerts = s.alerts || [];
    alert.hidden = alerts.length === 0;
    alert.textContent = 'CẢNH BÁO: ' + alerts.join(', ');
    el.classList.toggle('alerting', alerts.length > 0);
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

  // Thanh dưới: các camera đang tắt / lỗi (thêm camera ở thẻ Cài đặt)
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

renderers.push(renderLive);

// ---------- Khung log (Server-Sent Events) ----------
// Vẫn nhận khi thẻ ẩn, quay lại thẻ là thấy đủ log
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
