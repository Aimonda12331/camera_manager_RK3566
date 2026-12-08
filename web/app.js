// Giao diện cam-manager - phần chung: gọi API, chuyển thẻ, đọc /api/state mỗi giây.
// Mỗi thẻ ở một file riêng (live.js, settings.js) và tự đăng ký hàm vẽ vào 'renderers'.
// Mọi chữ lấy từ server đều gán bằng textContent (không chèn HTML).

const $ = (id) => document.getElementById(id);
let state = null;
const renderers = [];   // hàm vẽ của từng thẻ, gọi sau mỗi lần đọc state

// ---------- Gọi API ----------
async function api(method, url, body) {
  const res = await fetch(url, { method, body });
  const data = await res.json().catch(() => ({ error: `server trả lời không hợp lệ (HTTP ${res.status})` }));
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
    $('conn').hidden = true;
    render();
  } catch (e) {
    $('conn').hidden = false;
  }
}

function render() {
  for (const fn of renderers) {
    try {
      fn(currentTab());
    } catch (e) {
      console.error(e);   // lỗi ở một thẻ không chặn các thẻ khác
    }
  }
}

// ---------- Sáng / tối: nhớ lựa chọn trong trình duyệt, lần đầu theo cài đặt của máy ----------
function applyTheme(t) {
  document.documentElement.dataset.theme = t;
  $('themeBtn').textContent = t === 'dark' ? '☀ Sáng' : '☾ Tối';
}
applyTheme(localStorage.getItem('theme') || (matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light'));
$('themeBtn').onclick = () => {
  const t = document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark';
  localStorage.setItem('theme', t);
  applyTheme(t);
};

window.addEventListener('hashchange', showTab);
// Chạy sau khi mọi file của các thẻ đã nạp xong
window.addEventListener('DOMContentLoaded', () => {
  showTab();
  refresh();
  setInterval(refresh, 1000);
});
