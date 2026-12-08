// Thẻ Hệ thống: nhiệt độ, CPU, NPU, RAM, thẻ nhớ, tần số. Chỉ đọc /api/system khi thẻ đang mở.

let sysBusy = false;

// Một ô số đo: tên, giá trị lớn, dòng phụ, thanh % (level: '' | 'warn' | 'hot')
function metric(title, value, sub, pct, level) {
  const el = document.createElement('div');
  el.className = 'metric';
  const t = document.createElement('div');
  t.className = 'muted';
  t.textContent = title;
  const v = document.createElement('div');
  v.className = 'value';
  v.textContent = value;
  const s = document.createElement('div');
  s.className = 'muted';
  s.textContent = sub;
  const bar = document.createElement('div');
  bar.className = 'meter';
  const fill = document.createElement('span');
  fill.className = level || '';
  fill.style.width = Math.max(0, Math.min(100, pct)) + '%';
  bar.appendChild(fill);
  el.append(t, v, bar, s);
  return el;
}

function uptimeText(sec) {
  const d = Math.floor(sec / 86400), h = Math.floor(sec % 86400 / 3600), m = Math.floor(sec % 3600 / 60);
  return (d ? `${d} ngày ` : '') + `${h} giờ ${m} phút`;
}

async function renderSystem(tab) {
  if (tab !== 'system' || sysBusy) return;
  sysBusy = true;
  try {
    const s = await api('GET', '/api/system');
    const items = [];

    for (const t of s.temps) {
      const lim = t.throttleC > 0 ? t.throttleC : 85;
      const level = t.c >= lim ? 'hot' : t.c >= lim - 10 ? 'warn' : '';
      items.push(metric(`Nhiệt độ ${t.name}`, `${t.c.toFixed(1)} °C`,
                        t.throttleC > 0 ? `chip hạ xung từ ${t.throttleC} °C` : '', t.c / lim * 100, level));
    }

    const c = s.cpu;
    items.push(metric('CPU', `${c.percent.toFixed(0)} %`, `${c.cores} nhân · ${c.mhz}/${c.maxMhz} MHz · load ${c.load}`,
                      c.percent, c.percent >= 90 ? 'hot' : c.percent >= 70 ? 'warn' : ''));

    // NPU: cộng thời gian nhận diện của các camera trong 1 giây
    const cams = state ? state.cameras.filter((x) => x.running && x.stats && x.stats.hasNpu) : [];
    const npu = cams.reduce((a, x) => a + x.stats.npuFps * x.stats.npuMs / 10, 0);
    const npuSub = cams.map((x) => `${x.name} ${x.stats.npuFps}×${x.stats.npuMs} ms`).join(' · ') || 'không camera nào nhận diện';
    items.push(metric('NPU (ước tính)', `${Math.min(100, npu).toFixed(0)} %`, npuSub, npu, npu >= 95 ? 'hot' : npu >= 80 ? 'warn' : ''));

    const m = s.mem;
    const memPct = m.usedMb / m.totalMb * 100;
    items.push(metric('RAM', `${(m.usedMb / 1024).toFixed(1)} / ${(m.totalMb / 1024).toFixed(1)} GB`, `${memPct.toFixed(0)} % đã dùng`,
                      memPct, memPct >= 90 ? 'hot' : memPct >= 75 ? 'warn' : ''));

    const d = s.disk;
    const diskPct = (d.totalGb - d.freeGb) / d.totalGb * 100;
    items.push(metric('Thẻ nhớ', `còn ${d.freeGb.toFixed(1)} GB`, `tổng ${d.totalGb.toFixed(1)} GB · ${diskPct.toFixed(0)} % đã dùng`,
                      diskPct, diskPct >= 95 ? 'hot' : diskPct >= 85 ? 'warn' : ''));

    for (const f of s.freq)
      items.push(metric(`Tần số ${f.name}`, `${f.mhz} MHz`, `tối đa ${f.maxMhz} MHz`, f.maxMhz ? f.mhz / f.maxMhz * 100 : 0, ''));

    items.push(metric('Máy đã chạy', uptimeText(s.uptimeS), '', 0, ''));
    $('sysGrid').replaceChildren(...items);
  } catch (e) {
    $('sysGrid').textContent = 'không đọc được /api/system: ' + e.message;
  } finally {
    sysBusy = false;
  }
}

renderers.push(renderSystem);
