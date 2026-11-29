// READER WiFi 传书 —— 内嵌网页
//
// 单页文件管理：面包屑 + 目录列表（进入/下载/重命名/删除）+ 新建文件夹
// + 上传（目标为当前目录，选择后列出文件名/大小，可单个移除）。
// 所有请求串行执行：设备只监听一个连接，并发请求只会互相等待。

#include "wifi_web_ui.h"

namespace reader::wifi {
namespace {

constexpr char kHtml[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1.0,user-scalable=no">
<title>READER 文件管理</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;background:#f5f5f5;color:#333;padding:16px;max-width:800px;margin:0 auto}
h1{font-size:1.35em;margin-bottom:6px}
.sub{color:#888;font-size:.8em;word-break:break-all;margin-bottom:14px}
.card{background:#fff;border-radius:10px;box-shadow:0 1px 3px rgba(0,0,0,.08);padding:14px;margin-bottom:14px}
.breadcrumb{font-size:.95em;word-break:break-all;line-height:1.7}
.breadcrumb a{color:#0366d6;text-decoration:none;cursor:pointer}
.breadcrumb a:hover{text-decoration:underline}
.breadcrumb .here{color:#333;font-weight:600}
.space{color:#888;font-size:.8em;margin-top:6px}
.toolbar{display:flex;gap:8px;margin-top:12px;flex-wrap:wrap}
.toolbar button{width:auto;margin:0;padding:8px 12px;font-size:.85em;background:#fff;color:#0366d6;border:1px solid #c8d4e6;border-radius:8px}
.toolbar button:hover{background:#eef5ff}
.pick{display:block;width:100%;border:2px dashed #c8d4e6;border-radius:8px;padding:18px 10px;text-align:center;color:#0366d6;cursor:pointer;font-size:.95em}
.pick input{display:none}
.target{color:#666;font-size:.82em;margin-top:10px;word-break:break-all}
#sel-summary{font-size:.88em;color:#333;margin-top:10px}
#sel-list{margin-top:4px}
.sel{display:flex;align-items:center;gap:8px;padding:7px 0;border-bottom:1px solid #f2f2f2;font-size:.86em}
.sel:last-child{border-bottom:none}
.sel .name{flex:1;min-width:0;word-break:break-all}
.sel .size{color:#999;white-space:nowrap;font-size:.82em}
.sel .note{color:#cf222e;white-space:nowrap;font-size:.78em}
.sel.bad .name{color:#cf222e}
.sel button{width:auto;margin:0;padding:2px 8px;font-size:.8em;background:#fff;color:#cf222e;border:1px solid #f0c0c4;border-radius:5px}
button{background:#0366d6;color:#fff;border:none;border-radius:8px;padding:11px 18px;font-size:.95em;width:100%;margin-top:12px;cursor:pointer}
button:disabled{background:#a8bdd6}
#bar-wrap{display:none;margin-top:12px}
.bar{background:#e4e4e4;border-radius:4px;height:8px;overflow:hidden}
.bar>div{background:#0366d6;height:100%;width:0;transition:width .2s}
#status{font-size:.85em;color:#555;margin-top:8px;word-break:break-all}
.file{display:flex;align-items:center;gap:8px;padding:10px 2px;border-bottom:1px solid #f0f0f0;font-size:.92em}
.file:last-child{border-bottom:none}
.file .icon{flex-shrink:0;width:20px;text-align:center}
.file .name{flex:1;min-width:0;word-break:break-all;cursor:pointer}
.file .size{color:#999;font-size:.8em;white-space:nowrap}
.file .actions{display:flex;gap:4px;flex-shrink:0}
.file .actions button{width:auto;margin:0;padding:3px 8px;font-size:.78em;background:#fff;color:#555;border:1px solid #ddd;border-radius:5px}
.file .actions button:hover{background:#eef5ff;color:#0366d6}
.empty{text-align:center;color:#999;padding:20px;font-size:.9em}
.toast{position:fixed;left:50%;bottom:24px;transform:translateX(-50%);background:#333;color:#fff;padding:10px 18px;border-radius:8px;font-size:.85em;max-width:90vw;display:none;z-index:10;word-break:break-all}
.toast.ok{background:#1a7f37}.toast.err{background:#cf222e}
</style>
</head>
<body>
<h1>📖 READER 文件管理</h1>
<div class="sub" id="device">正在读取设备状态...</div>

<div class="card">
  <div class="breadcrumb" id="breadcrumb"></div>
  <div class="space" id="space"></div>
  <div class="toolbar">
    <button id="upBtn">⬆ 上级</button>
    <button id="mkdirBtn">📁 新建文件夹</button>
    <button id="refreshBtn">🔄 刷新</button>
  </div>
</div>

<div class="card">
  <label class="pick">📄 选择文件（.txt / .bmp / .jpg / .jpeg / .epub，可多选）
    <input type="file" id="picker" accept=".txt,.bmp,.jpg,.jpeg,.epub" multiple>
  </label>
  <div id="sel-summary"></div>
  <div id="sel-list"></div>
  <div class="target" id="target">将上传到 /</div>
  <button id="upload" disabled>上传到阅读器</button>
  <div id="bar-wrap"><div class="bar"><div id="bar"></div></div><div id="status">准备上传...</div></div>
</div>

<div class="card">
  <div id="list"><div class="empty">加载中...</div></div>
</div>

<div class="toast" id="toast"></div>

<script>
const picker = document.getElementById('picker');
const uploadBtn = document.getElementById('upload');

const state = {
  path: '/',
  selected: [],
  busy: false,
  chain: Promise.resolve()
};

/* 单连接设备：所有请求排在同一条 Promise 链上，避免并发。 */
function enqueue(task) {
  const run = state.chain.then(task, task);
  state.chain = run.then(function() {}, function() {});
  return run;
}

function toast(msg, ok) {
  const t = document.getElementById('toast');
  t.textContent = msg;
  t.className = 'toast ' + (ok ? 'ok' : 'err');
  t.style.display = 'block';
  clearTimeout(toast.timer);
  toast.timer = setTimeout(function() { t.style.display = 'none'; }, 4000);
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, function(c) {
    return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c];
  });
}

function human(bytes) {
  if (!bytes) return '0 B';
  const u = ['B', 'KB', 'MB', 'GB'];
  const i = Math.floor(Math.log(bytes) / Math.log(1024));
  return (bytes / Math.pow(1024, i)).toFixed(i ? 1 : 0) + ' ' + u[i];
}

function megabytes(bytes) {
  return (bytes / (1024 * 1024)).toFixed(2) + ' MB';
}

function isAllowed(name) {
  return /\.(txt|bmp|epub|jpe?g)$/i.test(name);
}

function isImage(name) {
  return /\.(bmp|jpe?g)$/i.test(name);
}

function isEpub(name) {
  return /\.epub$/i.test(name);
}

function joinPath(dir, name) {
  return dir === '/' ? '/' + name : dir + '/' + name;
}

function parentPath(path) {
  if (path === '/') return '/';
  const idx = path.lastIndexOf('/');
  return idx <= 0 ? '/' : path.slice(0, idx);
}

/* 超长文件名省略中间，保留扩展名。 */
function shortName(name) {
  const max = 28;
  if (name.length <= max) return name;
  const dot = name.lastIndexOf('.');
  let ext = dot > 0 ? name.slice(dot) : '';
  if (ext.length > 8) ext = '';
  const base = ext ? name.slice(0, dot) : name;
  const keep = Math.max(6, max - ext.length - 1);
  return base.slice(0, keep) + '…' + ext;
}

function invalidName(name) {
  return !name || name === '.' || name === '..' || /[/\\\x00-\x1f]/.test(name);
}

function button(label, onclick) {
  const b = document.createElement('button');
  b.textContent = label;
  b.addEventListener('click', function(e) {
    e.stopPropagation();
    onclick();
  });
  return b;
}

// ── 面包屑 / 空间 ───────────────────────────────────────────────

function renderBreadcrumb() {
  const bc = document.getElementById('breadcrumb');
  bc.textContent = '';
  const root = document.createElement('a');
  root.textContent = '📂 /sdcard';
  root.addEventListener('click', function() { cd('/'); });
  bc.appendChild(root);

  if (state.path !== '/') {
    const parts = state.path.split('/').filter(Boolean);
    let cumulative = '';
    for (const part of parts) {
      cumulative += '/' + part;
      bc.appendChild(document.createTextNode(' / '));
      if (cumulative === state.path) {
        const here = document.createElement('span');
        here.className = 'here';
        here.textContent = part;
        bc.appendChild(here);
      } else {
        const a = document.createElement('a');
        a.textContent = part;
        const target = cumulative;
        a.addEventListener('click', function() { cd(target); });
        bc.appendChild(a);
      }
    }
  }
  document.getElementById('target').textContent =
    '将上传到 /sdcard' + (state.path === '/' ? '' : state.path);
}

function updateTarget() {
  document.getElementById('target').textContent =
    '将上传到 /sdcard' + (state.path === '/' ? '' : state.path);
}

// ── 目录列表 ────────────────────────────────────────────────────

function renderList(entries) {
  const list = document.getElementById('list');
  list.textContent = '';
  if (!Array.isArray(entries) || entries.length === 0) {
    const empty = document.createElement('div');
    empty.className = 'empty';
    empty.textContent = '📂 空目录';
    list.appendChild(empty);
    return;
  }

  for (const entry of entries) {
    const row = document.createElement('div');
    row.className = 'file';

    const icon = document.createElement('span');
    icon.className = 'icon';
    icon.textContent = entry.isDir ? '📁' : (isImage(entry.name) ? '🖼' : ((entry.isText || isEpub(entry.name)) ? '📖' : '📄'));

    const name = document.createElement('span');
    name.className = 'name';
    name.textContent = entry.name;

    const size = document.createElement('span');
    size.className = 'size';
    size.textContent = entry.isDir ? '目录' : human(entry.size);

    const actions = document.createElement('span');
    actions.className = 'actions';
    const full = joinPath(state.path, entry.name);

    if (entry.isDir) {
      name.addEventListener('click', function() { cd(full); });
      actions.appendChild(button('进入', function() { cd(full); }));
      actions.appendChild(button('重命名', function() { renameItem(full, entry.name); }));
      actions.appendChild(button('删除', function() { deleteItem(full, true, entry.name); }));
    } else {
      name.addEventListener('click', function() { downloadFile(full); });
      actions.appendChild(button('下载', function() { downloadFile(full); }));
      actions.appendChild(button('重命名', function() { renameItem(full, entry.name); }));
      actions.appendChild(button('删除', function() { deleteItem(full, false, entry.name); }));
    }

    row.appendChild(icon);
    row.appendChild(name);
    row.appendChild(size);
    row.appendChild(actions);
    list.appendChild(row);
  }
}

async function loadDir() {
  const list = document.getElementById('list');
  list.innerHTML = '<div class="empty">加载中...</div>';
  renderBreadcrumb();
  try {
    const res = await fetch('/api/list?path=' + encodeURIComponent(state.path), { cache: 'no-store' });
    const data = await res.json();
    if (!res.ok) throw new Error((data && data.error) || ('HTTP ' + res.status));
    renderList(data.entries || []);
  } catch (e) {
    list.innerHTML = '<div class="empty">列表加载失败：' + escapeHtml(e.message) + '</div>';
  }
}

function refresh() {
  return enqueue(loadDir);
}

function cd(path) {
  state.path = path;
  updateTarget();
  refresh();
}

function goUp() {
  if (state.path === '/') return;
  cd(parentPath(state.path));
}

// ── 状态 ────────────────────────────────────────────────────────

async function loadStatus() {
  try {
    const res = await fetch('/api/status', { cache: 'no-store' });
    const d = await res.json();
    document.getElementById('device').textContent =
      'WiFi: ' + d.ssid + '　IP: ' + d.ip;
    document.getElementById('space').textContent =
      '剩余空间 ' + human(d.free) + ' / 共 ' + human(d.total);
  } catch (e) {
    document.getElementById('device').textContent = '设备状态读取失败';
  }
}

// ── 文件操作 ────────────────────────────────────────────────────

function downloadFile(path) {
  if (state.busy) { toast('正在上传，请稍候', false); return; }
  /* 下载会让浏览器离开本页，仍然排到队列末尾，避免和列表/上传并发。 */
  enqueue(function() {
    window.location = '/api/download?path=' + encodeURIComponent(path);
  });
}

function renameItem(fullPath, oldName) {
  const input = prompt('将 "' + oldName + '" 重命名为：', oldName);
  if (input === null) return;
  const name = input.trim();
  if (name === oldName) return;
  if (invalidName(name)) { toast('文件名不合法', false); return; }
  if (!confirm('确定将 "' + oldName + '" 重命名为 "' + name + '" 吗？')) return;

  const target = joinPath(state.path, name);
  enqueue(async function() {
    try {
      const res = await fetch('/api/rename', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ from: fullPath, to: target })
      });
      const d = await res.json().catch(function() { return {}; });
      if (res.ok && d.status === 'ok') toast('✅ 已重命名', true);
      else toast('❌ ' + (d.error || ('HTTP ' + res.status)), false);
    } catch (e) {
      toast('❌ 重命名失败：' + e.message, false);
    }
    await loadDir();
  });
}

function deleteItem(fullPath, isDir, name) {
  const hint = isDir ? '\n（目录非空时会再次询问）' : '\n此操作不可恢复。';
  if (!confirm('确定删除 "' + name + '" 吗？' + hint)) return;

  enqueue(async function() {
    try {
      let res = await fetch('/api/delete?path=' + encodeURIComponent(fullPath), { method: 'DELETE' });
      let d = await res.json().catch(function() { return {}; });
      if (res.status === 409 && isDir) {
        if (!confirm('目录 "' + name + '" 非空，是否连同其中所有内容一起删除？此操作不可恢复。')) return;
        res = await fetch('/api/delete?path=' + encodeURIComponent(fullPath) + '&recursive=1', { method: 'DELETE' });
        d = await res.json().catch(function() { return {}; });
      }
      if (res.ok && d.status === 'ok') toast('🗑 已删除', true);
      else toast('❌ ' + (d.error || ('HTTP ' + res.status)), false);
    } catch (e) {
      toast('❌ 删除失败：' + e.message, false);
    }
    await loadDir();
  });
}

function makeDirectory() {
  const input = prompt('新建文件夹名称：');
  if (input === null) return;
  const name = input.trim();
  if (invalidName(name)) { toast('文件夹名不合法', false); return; }

  const target = joinPath(state.path, name);
  enqueue(async function() {
    try {
      const res = await fetch('/api/mkdir', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ path: target })
      });
      const d = await res.json().catch(function() { return {}; });
      if (res.ok && d.status === 'ok') toast('✅ 文件夹已创建', true);
      else toast('❌ ' + (d.error || ('HTTP ' + res.status)), false);
    } catch (e) {
      toast('❌ 创建失败：' + e.message, false);
    }
    await loadDir();
  });
}

// ── 选择文件 / 上传 ─────────────────────────────────────────────

function renderSelected() {
  const list = document.getElementById('sel-list');
  const summary = document.getElementById('sel-summary');
  list.textContent = '';

  let total = 0;
  let skipped = 0;
  for (const f of state.selected) {
    total += f.size;
    if (!isAllowed(f.name)) skipped += 1;
  }

  if (state.selected.length === 0) {
    summary.textContent = '';
  } else {
    summary.textContent = '已选 ' + state.selected.length + ' 个文件，共 ' +
      megabytes(total) + (skipped ? '（' + skipped + ' 个将被跳过）' : '');
  }

  state.selected.forEach(function(file, index) {
    const row = document.createElement('div');
    row.className = 'sel' + (isAllowed(file.name) ? '' : ' bad');

    const name = document.createElement('span');
    name.className = 'name';
    name.textContent = shortName(file.name);
    name.title = file.name;

    const size = document.createElement('span');
    size.className = 'size';
    size.textContent = human(file.size);

    row.appendChild(name);
    row.appendChild(size);

    if (!isAllowed(file.name)) {
      const note = document.createElement('span');
      note.className = 'note';
      note.textContent = '不支持，将跳过';
      row.appendChild(note);
    }

    row.appendChild(button('✕', function() {
      state.selected.splice(index, 1);
      renderSelected();
    }));

    list.appendChild(row);
  });

  uploadBtn.disabled = state.busy || state.selected.filter(function(f) {
    return isAllowed(f.name);
  }).length === 0;
}

function setBusyUI(on) {
  state.busy = on;
  uploadBtn.textContent = on ? '上传中...' : '上传到阅读器';
  document.getElementById('bar-wrap').style.display = on ? 'block' : 'none';
  if (!on) {
    document.getElementById('bar').style.width = '0%';
  }
  uploadBtn.disabled = on || state.selected.filter(function(f) {
    return isAllowed(f.name);
  }).length === 0;
}

function uploadOne(file, dir) {
  return new Promise(function(resolve, reject) {
    const fd = new FormData();
    fd.append('file', file, file.name);
    const xhr = new XMLHttpRequest();
    xhr.open('POST', '/api/upload?dir=' + encodeURIComponent(dir));
    xhr.upload.onprogress = function(e) {
      if (!e.lengthComputable) return;
      const pct = Math.round(e.loaded * 100 / e.total);
      document.getElementById('bar').style.width = pct + '%';
      document.getElementById('status').textContent =
        '上传中: ' + file.name + ' (' + pct + '%)';
    };
    xhr.onload = function() {
      resolve({ status: xhr.status, text: xhr.responseText });
    };
    xhr.onerror = function() { reject(new Error('网络错误')); };
    xhr.send(fd);
  });
}

async function uploadAll() {
  if (state.busy) return;
  const files = state.selected.filter(function(f) { return isAllowed(f.name); });
  if (files.length === 0) return;

  setBusyUI(true);
  let saved = 0;
  const dir = state.path;

  for (let i = 0; i < files.length; i++) {
    const file = files[i];
    document.getElementById('bar').style.width = '0%';
    document.getElementById('status').textContent =
      '上传中 ' + (i + 1) + '/' + files.length + ': ' + file.name;
    try {
      const res = await uploadOne(file, dir);
      let data = null;
      try { data = JSON.parse(res.text); } catch (e) {}
      if (res.status === 200 && data && data.status === 'ok') {
        saved += 1;
        const got = data.files && data.files[0] ? data.files[0].name : file.name;
        toast('✅ 已保存: ' + got, true);
      } else {
        const why = (data && data.error) || ('HTTP ' + res.status);
        toast('❌ ' + file.name + ': ' + why, false);
      }
    } catch (e) {
      toast('❌ ' + file.name + ': ' + e.message, false);
    }
  }

  document.getElementById('bar').style.width = '100%';
  document.getElementById('status').textContent = '上传完成';
  state.selected = [];
  picker.value = '';
  setBusyUI(false);
  renderSelected();
  toast('上传完成：成功 ' + saved + ' / ' + files.length, saved === files.length);

  await loadDir();
  await loadStatus();
}

picker.addEventListener('change', function() {
  state.selected = Array.from(picker.files || []);
  renderSelected();
});

uploadBtn.addEventListener('click', function() {
  enqueue(uploadAll);
});

document.getElementById('upBtn').addEventListener('click', goUp);
document.getElementById('mkdirBtn').addEventListener('click', makeDirectory);
document.getElementById('refreshBtn').addEventListener('click', function() { refresh(); });

renderBreadcrumb();
renderSelected();
enqueue(loadStatus);
refresh();
</script>
</body>
</html>
)HTML";

}  // namespace

std::string_view web_ui_html() { return std::string_view(kHtml); }

}  // namespace reader::wifi
