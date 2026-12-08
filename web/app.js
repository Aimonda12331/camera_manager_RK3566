// Giao diện cam-manager - phần chung: gọi API, chuyển thẻ, đọc /api/state mỗi giây.
// Mỗi thẻ ở một file riêng (live.js, settings.js) và tự đăng ký hàm vẽ vào 'renderers'.
// Mọi chữ lấy từ server đều gán bằng textContent (không chèn HTML).

const $ = (id) => document.getElementById(id);
let state = null;
const renderers = [];   // hàm vẽ của từng thẻ, gọi sau mỗi lần đọc state

// ---------- Gọi API ----------
async function api(method, url, body) {
  const res = await fetch(url, { method, body });
  const data = await res.json().catch(() => ({ error: 'server trả lời không hợp lệ' }));
  if (!res.ok) throw new Error(data.error || res.statusText);
  return data;
}

async function act(method, url, body) {
  try {
    await api(method, url, body);
  } catch (e) {
    alert(e.message);
  }
  refresh();
}

// ---------- Chuyển thẻ theo địa chỉ #live, #settings... ----------
function currentTab() {
  const name = location.hash.slice(1);
  return $('tab-' + name) ? name : 'live';
}

function showTab() {
  const cur = currentTab();
  for (const s of document.querySelectorAll('.tab')) s.hidden = s.id !== 'tab-' + cur;
  for (const a of $('tabs').querySelectorAll('a')) a.classList.toggle('active', a.hash === '#' + cur);
  if (state) render();
}

// ---------- Làm mới ----------
async function refresh() {
  try {
    state = await api('GET', '/api/state');
    render();
  } catch (e) {
    $('summary').textContent = 'mất kết nối tới cam_manager';
  }
}

function render() {
  const running = state.cameras.filter((c) => c.running);
  const npu = running.reduce((a, c) => a + (c.stats && c.stats.hasNpu ? c.stats.npuFps : 0), 0);
  $('summary').textContent = `${running.length}/${state.maxRunning} camera đang chạy · NPU tổng ${npu} lần/giây`;
  for (const fn of renderers) {
    try {
      fn(currentTab());
    } catch (e) {
      console.error(e);   // lỗi ở một thẻ không chặn các thẻ khác
    }
  }
}

window.addEventListener('hashchange', showTab);
// Chạy sau khi mọi file của các thẻ đã nạp xong
window.addEventListener('DOMContentLoaded', () => {
  showTab();
  refresh();
  setInterval(refresh, 1000);
});
