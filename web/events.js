// Thẻ Sự kiện: xem sự kiện đã lưu theo ngày (phát hiện + lỗi), lọc theo camera / loại / lớp.
// Chỉ đọc server khi thẻ đang mở, 5 giây một lần (hoặc ngay khi đổi bộ lọc).

let evData = [];         // sự kiện của ngày đang xem
let evLoaded = 0;        // thời điểm đọc gần nhất (ms)
let evBusy = false;
const kEvShow = 500;     // hiện tối đa bấy nhiêu dòng mới nhất

function setOptions(sel, values, allText) {
  const cur = sel.value;
  const have = [...sel.options].slice(allText ? 1 : 0).map((o) => o.value);
  if (have.join() === values.join()) return;
  sel.replaceChildren(...(allText ? [new Option(allText, '')] : []), ...values.map((v) => new Option(v, v)));
  sel.value = values.includes(cur) ? cur : (allText ? '' : values[0] || '');
}

async function loadEvents() {
  evBusy = true;
  try {
    const [days, storage] = await Promise.all([api('GET', '/api/history'), api('GET', '/api/storage')]);
    const st = storage.status;
    $('evStatus').textContent = `${st.usedMb} / ${st.maxMb} MB · giữ ${st.keepDays} ngày`;
    $('evError').textContent = st.error || '';
    setOptions($('evDay'), days, null);
    evData = $('evDay').value ? await api('GET', `/api/history/${$('evDay').value}`) : [];
    evLoaded = Date.now();
    showEvents();
  } catch (e) {
    $('evError').textContent = 'không đọc được sự kiện: ' + e.message;
  } finally {
    evBusy = false;
  }
}

function showEvents() {
  setOptions($('evCam'), [...new Set(evData.map((e) => e.cam).filter(Boolean))].sort(), 'Tất cả');
  setOptions($('evLabel'), [...new Set(evData.filter((e) => e.label).map((e) => e.label))].sort(), 'Tất cả');
  const cam = $('evCam').value, type = $('evType').value, label = $('evLabel').value;
  const list = evData.filter((e) => (!cam || e.cam === cam) && (!type || e.type === type) &&
                                    (!label || e.label === label));

  // Tóm tắt: số lần theo lớp + số lỗi (theo bộ lọc camera)
  const count = {};
  for (const e of list) {
    const k = e.type === 'hit' ? e.label : e.type === 'zone' ? `vùng ${e.zone}` : 'lỗi';
    count[k] = (count[k] || 0) + 1;
  }
  $('evSummary').textContent = list.length
    ? `${list.length} sự kiện: ` + Object.entries(count).map(([k, n]) => `${k} ${n}`).join(' · ') +
      (list.length > kEvShow ? ` (hiện ${kEvShow} dòng mới nhất)` : '')
    : (evData.length ? 'Không có sự kiện khớp bộ lọc' : 'Chưa có sự kiện nào được lưu');

  // Bảng: mới nhất trước
  const rows = $('evRows');
  const heads = [...rows.closest('table').querySelectorAll('th')].map((th) => th.textContent);
  rows.replaceChildren(...list.slice(-kEvShow).reverse().map((e) => {
    const tr = document.createElement('tr');
    const what = e.type === 'hit' ? `phát hiện ${e.label} ${e.score}%`
      : e.type === 'zone' ? `vào vùng ${e.zone}: ${e.label} ${e.score}%` : e.text;
    [e.t, e.cam || '—', what].forEach((v, i) => {
      const td = document.createElement('td');
      td.textContent = v;
      td.dataset.label = heads[i];
      if (i === 2) td.className = e.type === 'hit' ? 'hit' : e.type === 'zone' ? 'zone' : 'err';
      tr.appendChild(td);
    });
    return tr;
  }));
}

function renderEvents(tab) {
  if (tab !== 'events' || evBusy) return;
  if (Date.now() - evLoaded >= 5000) loadEvents();
}

renderers.push(renderEvents);
$('evDay').onchange = () => { evLoaded = 0; renderEvents(currentTab()); };
for (const id of ['evCam', 'evType', 'evLabel']) $(id).onchange = showEvents;
