import { EPMWebUSBClient, normalizeEpmPath, isProtectedEpmPath } from './epm-webusb.js';

const REPO = 'Rafael-Ikaros/ArkEpass-RTOS';
const RAW_BASE = `https://raw.githubusercontent.com/${REPO}`;
const GH_BASE = `https://github.com/${REPO}`;
const OPS_PAGE_SIZE = 24;

const client = new EPMWebUSBClient();

const state = {
  mirror: localStorage.getItem('arkepass_web_mirror') || '',
  devInfo: null,
  appsTarget: 'flash',
  opsTarget: 'flash',
  appsCatalog: [],
  installedAppsFlash: new Set(),
  installedAppsSD: new Set(),
  opsCatalog: [],
  opsFiltered: [],
  opsPage: 1,
  fmDrive: '1:',
  fmPath: '1:/',
  otaFile: null,
  cliHistory: [],
  cliHistIdx: -1,
  busy: false,
};

const $ = (id) => document.getElementById(id);

let toastTimer = null;
function toast(msg, ms = 3200) {
  const el = $('toast');
  if (!el) return;
  el.textContent = msg;
  el.classList.add('show');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => el.classList.remove('show'), ms);
}

function fmtSize(bytes) {
  const b = Number(bytes || 0);
  if (b <= 0) return '0 B';
  if (b < 1024) return `${b} B`;
  if (b < 1024 * 1024) return `${(b / 1024).toFixed(1)} KB`;
  return `${(b / (1024 * 1024)).toFixed(2)} MB`;
}

function applyMirror(rawURL) {
  const u = String(rawURL || '').trim();
  const p = String(state.mirror || '').trim();
  if (!u || !p) return u;
  const pref = p.endsWith('/') ? p : `${p}/`;
  if (u.startsWith(pref)) return u;
  if (
    u.startsWith('https://github.com/') ||
    u.startsWith('https://raw.githubusercontent.com/') ||
    u.startsWith('https://objects.githubusercontent.com/')
  ) {
    return pref + u;
  }
  return u;
}

async function sha256Hex(bytes) {
  if (!globalThis.crypto || !crypto.subtle) return '';
  const digest = await crypto.subtle.digest('SHA-256', bytes);
  return Array.from(new Uint8Array(digest))
    .map((b) => b.toString(16).padStart(2, '0'))
    .join('');
}

function setProgress(prefix, visible, pct, stage) {
  const box = $(`${prefix}-prog-box`);
  if (!box) return;
  box.style.display = visible ? 'flex' : 'none';
  if (visible) {
    const p = Math.max(0, Math.min(100, Math.round(pct || 0)));
    $(`${prefix}-prog-stage`).textContent = stage || '';
    $(`${prefix}-prog-pct`).textContent = `${p}%`;
    $(`${prefix}-prog-bar`).style.width = `${p}%`;
  }
}

function formatTimeSyncCommand(date = new Date()) {
  const epoch = Math.floor(date.getTime() / 1000);
  let tzHours = Math.round(-date.getTimezoneOffset() / 60);
  if (tzHours < -12) tzHours = -12;
  if (tzHours > 14) tzHours = 14;
  const pad2 = (n) => String(n).padStart(2, '0');
  const tzLabel = tzHours >= 0 ? `UTC+${tzHours}` : `UTC${tzHours}`;
  const display =
    `${date.getFullYear()}-${pad2(date.getMonth() + 1)}-${pad2(date.getDate())} ` +
    `${pad2(date.getHours())}:${pad2(date.getMinutes())}:${pad2(date.getSeconds())} (${tzLabel})`;
  return { cmd: `time set ${epoch} ${tzHours}`, display };
}

function escapeHtml(s) {
  return String(s || '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

// ---- Pure-JS ZIP Extractor (STORED + native DecompressionStream deflate-raw) ----

async function inflateRawBytes(compBytes) {
  if (typeof DecompressionStream === 'undefined') {
    throw new Error('当前浏览器缺少 DecompressionStream 支持，请升级至 Chrome 80+ / Edge 80+');
  }
  const ds = new DecompressionStream('deflate-raw');
  const stream = new Blob([compBytes]).stream().pipeThrough(ds);
  const ab = await new Response(stream).arrayBuffer();
  return new Uint8Array(ab);
}

async function parseZipEntries(arrayBuffer) {
  const u8 = new Uint8Array(arrayBuffer);
  const view = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  const decoder = new TextDecoder();

  // Locate End of Central Directory (EOCD) signature 0x06054b50
  const minPos = Math.max(0, u8.length - 65557);
  let eocdOff = -1;
  for (let i = u8.length - 22; i >= minPos; i--) {
    if (view.getUint32(i, true) === 0x06054b50) {
      eocdOff = i;
      break;
    }
  }
  if (eocdOff < 0) {
    throw new Error('无效的 ZIP 压缩包（未找到 EOCD 记录）');
  }

  const totalEntries = view.getUint16(eocdOff + 10, true);
  const cdOffset = view.getUint32(eocdOff + 16, true);
  let off = cdOffset;
  const rawFiles = [];

  for (let idx = 0; idx < totalEntries; idx++) {
    if (off + 46 > u8.length || view.getUint32(off, true) !== 0x02014b50) {
      throw new Error('ZIP 中央目录损坏');
    }
    const method = view.getUint16(off + 10, true);
    const compSize = view.getUint32(off + 20, true);
    const nameLen = view.getUint16(off + 28, true);
    const extraLen = view.getUint16(off + 30, true);
    const commentLen = view.getUint16(off + 32, true);
    const localOff = view.getUint32(off + 42, true);
    const rawName = decoder.decode(u8.subarray(off + 46, off + 46 + nameLen)).replace(/\\/g, '/');
    off += 46 + nameLen + extraLen + commentLen;

    if (!rawName || rawName.endsWith('/')) continue;
    if (rawName.startsWith('/') || /^[a-zA-Z]:/.test(rawName)) {
      throw new Error(`ZIP 包含非法绝对路径: ${rawName}`);
    }
    const parts = rawName.split('/').filter((p) => p && p !== '.');
    if (parts.some((p) => p === '..')) {
      throw new Error(`ZIP 包含非法路径穿越: ${rawName}`);
    }
    if (parts[0] === '__MACOSX' || parts[parts.length - 1] === '.DS_Store') continue;

    if (localOff + 30 > u8.length || view.getUint32(localOff, true) !== 0x04034b50) {
      throw new Error(`ZIP 本地文件头无效: ${rawName}`);
    }
    const lNameLen = view.getUint16(localOff + 26, true);
    const lExtraLen = view.getUint16(localOff + 28, true);
    const dataOff = localOff + 30 + lNameLen + lExtraLen;
    if (dataOff + compSize > u8.length) {
      throw new Error(`ZIP 文件数据截断: ${rawName}`);
    }
    const comp = u8.subarray(dataOff, dataOff + compSize);
    let data;
    if (method === 0) {
      data = comp.slice();
    } else if (method === 8) {
      data = await inflateRawBytes(comp);
    } else {
      throw new Error(`不支持的 ZIP 压缩算法 (${method}): ${rawName}`);
    }
    rawFiles.push({ rel: parts.join('/'), data });
  }

  if (rawFiles.length === 0) {
    throw new Error('ZIP 压缩包内没有有效文件');
  }

  // Strip common single top-level directory (matching tools/gen_store_index.py)
  const topDirs = new Set(rawFiles.filter((f) => f.rel.includes('/')).map((f) => f.rel.split('/')[0]));
  const hasRootFile = rawFiles.some((f) => !f.rel.includes('/'));
  let stripPrefix = '';
  let suggestedId = '';
  if (!hasRootFile && topDirs.size === 1) {
    suggestedId = [...topDirs][0];
    stripPrefix = `${suggestedId}/`;
  }

  const files = rawFiles
    .map((f) => ({
      rel: stripPrefix && f.rel.startsWith(stripPrefix) ? f.rel.slice(stripPrefix.length) : f.rel,
      data: f.data,
    }))
    .filter((f) => f.rel);

  const hasEpconfig = files.some((f) => f.rel.toLowerCase() === 'epconfig.json');
  if (!hasEpconfig) {
    throw new Error('压缩包内未找到 epconfig.json（须位于根目录或单一顶层子目录内）');
  }

  return { files, suggestedId };
}

// ---- Device UI State Synchronization ----

function updateConnectionUI() {
  const on = client.connected;
  $('btn-connect').style.display = on ? 'none' : 'inline-flex';
  $('btn-disconnect').style.display = on ? 'inline-flex' : 'none';
  $('btn-sync-time').disabled = !on;
  $('btn-refresh-overview').disabled = !on;
  $('btn-fm-refresh').disabled = !on;
  $('btn-fm-mkdir').disabled = !on;
  $('btn-fm-upload').disabled = !on;
  $('cli-input').disabled = !on;
  $('btn-cli-send').disabled = !on;
  $('btn-ota-start').disabled = !(on && state.otaFile);

  document.querySelectorAll('[data-cmd], [data-cli]').forEach((btn) => {
    btn.disabled = !on;
  });

  if (!on || !state.devInfo) {
    $('st-conn').textContent = '未连接（请将设备切至 EPASS 模式）';
    $('st-conn').style.color = 'var(--muted)';
    $('st-serial').textContent = '—';
    $('st-model').textContent = '—';
    $('st-kernel').textContent = '—';
    $('st-storage').textContent = '—';
    return;
  }

  const d = state.devInfo;
  $('st-conn').textContent = 'WebUSB EPM 已连接';
  $('st-conn').style.color = 'var(--ok)';
  $('st-serial').textContent = d.serial || '—';
  $('st-model').textContent = [d.model, d.screen].filter(Boolean).join(' · ') || 'ArkEPass';
  $('st-kernel').textContent = [d.kernel, d.arch].filter(Boolean).join(' / ') || 'FreeRTOS';
  const flashTxt = d.nandTotalBytes
    ? `Flash ${fmtSize(d.nandFreeBytes)}/${fmtSize(d.nandTotalBytes)}`
    : 'Flash —';
  const sdTxt = d.sdMounted
    ? ` · TF ${fmtSize(d.sdFreeBytes)}/${fmtSize(d.sdTotalBytes)}`
    : ' · 无 TF';
  $('st-storage').textContent = flashTxt + sdTxt;
}

async function syncDeviceTime(manual = false) {
  if (!client.connected) return;
  const { cmd, display } = formatTimeSyncCommand(new Date());
  try {
    const res = await client.execCommand(cmd, 4000);
    if (res.stdout && res.stdout.toLowerCase().includes('unknown command')) {
      if (manual) toast('当前设备固件暂不支持 time set 校时指令');
      return;
    }
    $('st-timesync').textContent = display;
    if (manual) {
      toast(`已同步设备时间: ${display}`);
      appendCli(`$ ${cmd}\n${res.stdout || '(OK)'}`);
    }
  } catch (err) {
    if (manual) toast(`校时失败: ${err.message}`);
  }
}

function parseOTAStatusText(text) {
  const out = { slot: '—', slotA: '—', slotB: '—', trial: '已确认' };
  const lines = String(text || '').split('\n');
  for (const ln of lines) {
    const mSlot = ln.match(/booted_slot\s*[:=]\s*([AB01])/i) || ln.match(/active\s+slot\s*[:=]\s*([AB])/i);
    if (mSlot) out.slot = mSlot[1] === '0' ? 'Slot A' : mSlot[1] === '1' ? 'Slot B' : `Slot ${mSlot[1].toUpperCase()}`;
    const mA = ln.match(/slot[_\s]*A[^A-Za-z0-9]*(.+)/i);
    if (mA) out.slotA = mA[1].trim();
    const mB = ln.match(/slot[_\s]*B[^A-Za-z0-9]*(.+)/i);
    if (mB) out.slotB = mB[1].trim();
    if (/trial[_\s]*pending\s*[:=]\s*1/i.test(ln) || /试启中|pending/i.test(ln)) {
      out.trial = '试启待确认';
    }
  }
  return out;
}

async function refreshDeviceOverview() {
  if (!client.connected) return;
  try {
    state.devInfo = await client.devInfo();
    updateConnectionUI();
    const res = await client.execCommand('ota status', 5000);
    const txt = (res.stdout || '').trim() || '(无输出)';
    $('ov-ota-raw').textContent = txt;
    const parsed = parseOTAStatusText(txt);
    $('ov-ota-slot').textContent = parsed.slot;
    $('ov-ota-a').textContent = parsed.slotA;
    $('ov-ota-b').textContent = parsed.slotB;
    $('ov-ota-trial').textContent = parsed.trial;
  } catch (err) {
    toast(`刷新设备信息失败: ${err.message}`);
  }
}

async function scanInstalledAppsOnDevice() {
  state.installedAppsFlash.clear();
  state.installedAppsSD.clear();
  if (!client.connected) return;
  try {
    const flashList = await client.fileList('1:/apps');
    flashList.dirs.forEach((d) => state.installedAppsFlash.add(d));
  } catch {
    // 1:/apps may not exist yet
  }
  if (state.devInfo && state.devInfo.sdMounted) {
    try {
      const sdList = await client.fileList('0:/apps');
      sdList.dirs.forEach((d) => state.installedAppsSD.add(d));
    } catch {
      // 0:/apps may not exist yet
    }
  }
  renderAppsGrid();
}

async function connectDevice(allowAny = false) {
  try {
    await client.connect({ allowAny });
    state.devInfo = await client.devInfo();
    updateConnectionUI();
    toast(`已连接设备: ${state.devInfo.model || state.devInfo.serial || 'ArkEPass'}`);
    // Auto clock sync on connect
    await syncDeviceTime(false);
    await Promise.allSettled([
      refreshDeviceOverview(),
      scanInstalledAppsOnDevice(),
      loadFileManagerDir(state.fmPath),
    ]);
  } catch (err) {
    if (err && err.name === 'NotFoundError') return; // User canceled picker
    toast(`连接失败: ${err.message || err}`);
    updateConnectionUI();
  }
}

async function disconnectDevice() {
  await client.disconnect();
  state.devInfo = null;
  state.installedAppsFlash.clear();
  state.installedAppsSD.clear();
  updateConnectionUI();
  renderAppsGrid();
  toast('已断开 WebUSB 设备');
}

// ---- Tab 2: Cloud App Store (store-apps) ----

async function loadCloudApps() {
  $('apps-count-badge').textContent = '加载中...';
  try {
    const url = applyMirror(`${RAW_BASE}/store-apps/index.json`);
    const resp = await fetch(url, { cache: 'no-store' });
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const data = await resp.json();
    state.appsCatalog = Array.isArray(data.apps) ? data.apps : [];
    $('apps-count-badge').textContent = `${state.appsCatalog.length} 款云端应用`;
    renderAppsGrid();
  } catch (err) {
    $('apps-count-badge').textContent = '加载失败';
    $('apps-grid').innerHTML = `<div class="card-sub">拉取 store-apps/index.json 失败：${escapeHtml(err.message)}（可尝试切换右上角 GitHub 加速镜像）</div>`;
  }
}

function renderAppsGrid() {
  const grid = $('apps-grid');
  if (!state.appsCatalog.length) {
    grid.innerHTML = '<div class="card-sub">暂无云端应用数据，请点击「刷新云端商店」。</div>';
    return;
  }
  const toSD = state.appsTarget === 'sd';
  const instSet = toSD ? state.installedAppsSD : state.installedAppsFlash;
  grid.innerHTML = '';

  for (const app of state.appsCatalog) {
    const installed = instSet.has(app.slug);
    const iconUrl = app.icon_path ? applyMirror(`${RAW_BASE}/store-apps/${app.icon_path}`) : '';
    const card = document.createElement('div');
    card.className = 'app-card';
    card.innerHTML = `
      <div class="app-top">
        ${iconUrl ? `<img class="app-icon" src="${escapeHtml(iconUrl)}" alt="" loading="lazy">` : '<div class="app-icon"></div>'}
        <div class="app-meta">
          <div class="app-name">
            <span>${escapeHtml(app.name || app.slug)}</span>
            <span class="badge">${escapeHtml(app.version || '')}</span>
            ${installed ? '<span class="badge ok">已安装</span>' : ''}
          </div>
          <div class="app-desc">${escapeHtml(app.desc || '')}</div>
        </div>
      </div>
      <div class="row spread" style="margin-top:auto">
        <span class="card-sub" style="font-family:var(--mono)">${escapeHtml(app.slug)} · ${fmtSize(app.size)}</span>
        <div class="row">
          <button type="button" class="sm primary" data-app-install="${escapeHtml(app.slug)}">${installed ? '重装/更新' : '安装'}</button>
          ${installed ? `<button type="button" class="sm danger" data-app-uninstall="${escapeHtml(app.slug)}">卸载</button>` : ''}
        </div>
      </div>
    `;
    grid.appendChild(card);
  }
}

async function installCloudApp(slug) {
  if (!client.connected) {
    toast('请先连接 WebUSB 设备');
    return;
  }
  const app = state.appsCatalog.find((a) => a.slug === slug);
  if (!app) return;

  const toSD = state.appsTarget === 'sd';
  const baseRel = toSD ? `sd/apps/${slug}` : `apps/${slug}`;
  try {
    setProgress('apps', true, 5, `正在下载 ${app.name} 元数据与程序包…`);
    const manResp = await fetch(applyMirror(`${RAW_BASE}/store-apps/${app.manifest_path}`));
    if (!manResp.ok) throw new Error(`下载 manifest.json 失败 (HTTP ${manResp.status})`);
    const manBytes = new Uint8Array(await manResp.arrayBuffer());

    let iconBytes = null;
    if (app.icon_path) {
      const iResp = await fetch(applyMirror(`${RAW_BASE}/store-apps/${app.icon_path}`));
      if (iResp.ok) iconBytes = new Uint8Array(await iResp.arrayBuffer());
    }

    const epappURL = app.download_url
      ? applyMirror(app.download_url)
      : applyMirror(`${RAW_BASE}/store-apps/${app.epapp_path}`);
    setProgress('apps', true, 20, `正在下载 ${app.slug}/app.epapp (${fmtSize(app.size)})…`);
    const binResp = await fetch(epappURL);
    if (!binResp.ok) throw new Error(`下载 app.epapp 失败 (HTTP ${binResp.status})`);
    const binBytes = new Uint8Array(await binResp.arrayBuffer());

    if (app.sha256) {
      setProgress('apps', true, 40, '正在校验 SHA-256…');
      const gotSha = await sha256Hex(binBytes);
      if (gotSha && gotSha.toLowerCase() !== String(app.sha256).toLowerCase()) {
        throw new Error(`SHA-256 校验失败: got ${gotSha.slice(0, 12)}, want ${app.sha256.slice(0, 12)}`);
      }
    }

    setProgress('apps', true, 45, `正在创建设备目录 ${baseRel}…`);
    await client.fileMkdir(baseRel, true);
    await client.filePut(`${baseRel}/manifest.json`, manBytes);
    if (iconBytes) {
      await client.filePut(`${baseRel}/icon.png`, iconBytes);
    }
    await client.filePut(`${baseRel}/app.epapp`, binBytes, (done, total) => {
      const pct = 50 + (total > 0 ? Math.round((done / total) * 44) : 44);
      setProgress('apps', true, pct, `正在推送 ${app.name} (${fmtSize(done)} / ${fmtSize(total)})…`);
    });

    setProgress('apps', true, 96, '正在触发设备重新扫描应用 (app reload)…');
    await client.execCommand('app reload', 8000).catch(() => {});
    setProgress('apps', true, 100, `安装完成: ${app.name}`);
    await scanInstalledAppsOnDevice();
    await refreshDeviceOverview();
    toast(`已安装 ${app.name} 到 ${toSD ? 'TF 卡' : '板载 Flash'}`);
    setTimeout(() => setProgress('apps', false), 1500);
  } catch (err) {
    setProgress('apps', false);
    toast(`安装 ${app.name} 失败: ${err.message}`);
  }
}

async function uninstallCloudApp(slug) {
  if (!client.connected) {
    toast('请先连接 WebUSB 设备');
    return;
  }
  const toSD = state.appsTarget === 'sd';
  if (!confirm(`确定从${toSD ? ' TF 卡' : '板载 Flash '}卸载应用「${slug}」吗？`)) return;
  const baseRel = toSD ? `sd/apps/${slug}` : `apps/${slug}`;
  try {
    setProgress('apps', true, 30, `正在移除 ${baseRel}…`);
    for (const f of ['app.epapp', 'manifest.json', 'icon.png']) {
      await client.fileDelete(`${baseRel}/${f}`).catch(() => {});
    }
    await client.fileDelete(baseRel).catch(() => {});
    await client.execCommand('app reload', 8000).catch(() => {});
    await scanInstalledAppsOnDevice();
    await refreshDeviceOverview();
    setProgress('apps', false);
    toast(`已卸载应用: ${slug}`);
  } catch (err) {
    setProgress('apps', false);
    toast(`卸载失败: ${err.message}`);
  }
}

// ---- Tab 3: Cloud Operator Library (store-operators) ----

async function loadCloudOperators() {
  $('ops-count-badge').textContent = '加载中...';
  try {
    const url = applyMirror(`${RAW_BASE}/store-operators/index.json`);
    const resp = await fetch(url, { cache: 'no-store' });
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const data = await resp.json();
    state.opsCatalog = Array.isArray(data.operators) ? data.operators : [];
    $('ops-count-badge').textContent = `${state.opsCatalog.length} 个云端干员`;

    const factions = [...new Set(state.opsCatalog.map((o) => o.faction).filter(Boolean))].sort();
    const sel = $('ops-faction-filter');
    const prev = sel.value;
    sel.innerHTML = '<option value="">全部分类</option>' +
      factions.map((f) => `<option value="${escapeHtml(f)}">${escapeHtml(f)}</option>`).join('');
    sel.value = prev;

    applyOperatorFilters();
  } catch (err) {
    $('ops-count-badge').textContent = '加载失败';
    $('ops-grid').innerHTML = `<div class="card-sub">拉取 store-operators/index.json 失败：${escapeHtml(err.message)}</div>`;
  }
}

function applyOperatorFilters() {
  const q = ($('ops-search').value || '').trim().toLowerCase();
  const fac = $('ops-faction-filter').value || '';
  const res = $('ops-res-filter').value || '';

  state.opsFiltered = state.opsCatalog.filter((op) => {
    if (fac && op.faction !== fac) return false;
    if (res && !String(op.resolution || '').includes(res)) return false;
    if (q) {
      const hay = [op.name, op.code_name, op.id, op.author, op.faction, ...(op.tags || [])]
        .filter(Boolean)
        .join(' ')
        .toLowerCase();
      if (!hay.includes(q)) return false;
    }
    return true;
  });
  state.opsPage = 1;
  renderOperatorsPage();
}

function renderOperatorsPage() {
  const grid = $('ops-grid');
  const pager = $('ops-pager');
  const total = state.opsFiltered.length;
  if (total === 0) {
    grid.innerHTML = '<div class="card-sub">没有匹配的干员素材，请调整筛选条件或拖入本地 `.zip` 包。</div>';
    pager.style.display = 'none';
    return;
  }

  const totalPages = Math.max(1, Math.ceil(total / OPS_PAGE_SIZE));
  if (state.opsPage > totalPages) state.opsPage = totalPages;
  const start = (state.opsPage - 1) * OPS_PAGE_SIZE;
  const slice = state.opsFiltered.slice(start, start + OPS_PAGE_SIZE);

  grid.innerHTML = '';
  for (const op of slice) {
    const prevUrl = op.preview_path
      ? applyMirror(`${RAW_BASE}/store-operators/${op.preview_path}`)
      : (op.preview_url ? applyMirror(op.preview_url) : '');
    const card = document.createElement('div');
    card.className = 'op-card';
    card.innerHTML = `
      <div class="op-cover">
        ${prevUrl ? `<img src="${escapeHtml(prevUrl)}" alt="${escapeHtml(op.name)}" loading="lazy">` : '<span class="card-sub">无预览图</span>'}
        <div class="op-cover-badges">
          ${op.faction ? `<span class="badge info">${escapeHtml(op.faction)}</span>` : '<span></span>'}
          ${op.resolution ? `<span class="badge">${escapeHtml(op.resolution)}</span>` : ''}
        </div>
      </div>
      <div class="op-body">
        <div class="op-title">
          <span>${escapeHtml(op.name)}</span>
          <span class="card-sub" style="font-family:var(--mono)">${fmtSize(op.size)}</span>
        </div>
        <div class="op-sub">${escapeHtml(op.author ? `作者: ${op.author}` : op.id)}</div>
        <div class="op-foot">
          <button type="button" class="sm primary" style="flex:1" data-op-push="${escapeHtml(op.id)}">推送到设备</button>
        </div>
      </div>
    `;
    grid.appendChild(card);
  }

  pager.style.display = 'flex';
  $('ops-page-info').textContent = `第 ${state.opsPage} / ${totalPages} 页 · 共 ${total} 个干员`;
  $('btn-ops-prev').disabled = state.opsPage <= 1;
  $('btn-ops-next').disabled = state.opsPage >= totalPages;
}

async function pushOperatorZipBuffer(opId, arrayBuffer, label) {
  if (!client.connected) {
    toast('请先连接 WebUSB 设备');
    return;
  }
  const toSD = state.opsTarget === 'sd';
  try {
    setProgress('ops', true, 10, `正在浏览器内解压 ${label}…`);
    const { files, suggestedId } = await parseZipEntries(arrayBuffer);
    const cleanId = (opId || suggestedId || 'custom_operator').replace(/[^a-zA-Z0-9._-]/g, '_');
    const baseRel = toSD ? `sd/assets/${cleanId}` : `assets/${cleanId}`;

    const totalBytes = files.reduce((acc, f) => acc + f.data.length, 0);
    let sentBytes = 0;

    setProgress('ops', true, 18, `创建设备目录 ${baseRel} (${files.length} 个文件)…`);
    await client.fileMkdir(baseRel, true);

    const createdDirs = new Set([baseRel]);
    for (let i = 0; i < files.length; i++) {
      const f = files[i];
      const fullRel = `${baseRel}/${f.rel}`;
      const slash = fullRel.lastIndexOf('/');
      if (slash > 0) {
        const parentDir = fullRel.slice(0, slash);
        if (!createdDirs.has(parentDir)) {
          await client.fileMkdir(parentDir, true);
          createdDirs.add(parentDir);
        }
      }
      const fileStart = sentBytes;
      await client.filePut(fullRel, f.data, (done) => {
        const cur = fileStart + done;
        const pct = 20 + (totalBytes > 0 ? Math.round((cur / totalBytes) * 74) : 74);
        setProgress('ops', true, pct, `推送 (${i + 1}/${files.length}) ${f.rel} · ${fmtSize(cur)}/${fmtSize(totalBytes)}`);
      });
      sentBytes += f.data.length;
    }

    setProgress('ops', true, 96, '推送完成，正在热刷新干员目录 (prts reload)…');
    await client.execCommand('prts reload', 8000).catch(() => {});
    setProgress('ops', true, 100, `已推送干员 ${label} -> ${toSD ? '0:/assets/' : '1:/assets/'}${cleanId}`);
    await refreshDeviceOverview();
    toast(`干员「${label}」推送成功并已热刷新！`);
    setTimeout(() => setProgress('ops', false), 1800);
  } catch (err) {
    setProgress('ops', false);
    toast(`推送干员失败: ${err.message}`);
  }
}

async function pushCloudOperator(opId) {
  if (!client.connected) {
    toast('请先连接 WebUSB 设备');
    return;
  }
  const op = state.opsCatalog.find((o) => o.id === opId);
  if (!op) return;

  const rawUrl = op.pack_path
    ? `${RAW_BASE}/store-operators/${op.pack_path}`
    : op.download_url;
  if (!rawUrl) {
    toast('该干员缺少压缩包地址');
    return;
  }
  const dlUrl = applyMirror(rawUrl);
  try {
    setProgress('ops', true, 5, `正在下载干员包 ${op.name} (${fmtSize(op.size)})…`);
    const resp = await fetch(dlUrl);
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const ab = await resp.arrayBuffer();
    if (op.sha256) {
      const got = await sha256Hex(new Uint8Array(ab));
      if (got && got.toLowerCase() !== String(op.sha256).toLowerCase()) {
        throw new Error('下载包 SHA-256 校验失败');
      }
    }
    await pushOperatorZipBuffer(op.id, ab, op.name);
  } catch (err) {
    setProgress('ops', false);
    const openManual = confirm(
      `浏览器直连下载「${op.name}」失败（${err.message}），可能是 GitHub Release 跨站 CORS 限制。\n\n` +
      `解决方法：\n1. 切换右上角 GitHub 加速镜像后重试；\n2. 点击「确定」用浏览器下载该 .zip 后直接拖入页面上方导入框。`
    );
    if (openManual) {
      window.open(dlUrl, '_blank', 'noopener');
    }
  }
}

// ---- Tab 4: Device File Manager ----

function renderBreadcrumbs() {
  const box = $('fm-breadcrumbs');
  const norm = normalizeEpmPath(state.fmPath);
  const parts = norm.displayPath.slice(3).split('/').filter(Boolean);
  box.innerHTML = '';

  const rootBtn = document.createElement('button');
  rootBtn.type = 'button';
  rootBtn.className = 'sm ghost';
  rootBtn.textContent = `${norm.drive}/`;
  rootBtn.onclick = () => loadFileManagerDir(`${norm.drive}/`);
  box.appendChild(rootBtn);

  let acc = `${norm.drive}/`;
  for (const part of parts) {
    const sep = document.createElement('span');
    sep.textContent = '/';
    sep.style.color = 'var(--dim)';
    box.appendChild(sep);
    acc = acc.endsWith('/') ? `${acc}${part}` : `${acc}/${part}`;
    const target = acc;
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'sm ghost';
    b.textContent = part;
    b.onclick = () => loadFileManagerDir(target);
    box.appendChild(b);
  }
}

async function loadFileManagerDir(rawPath) {
  if (!client.connected) return;
  try {
    const res = await client.listEntries(rawPath);
    state.fmDrive = res.drive;
    state.fmPath = res.displayPath;
    document.querySelectorAll('#fm-drive-seg button').forEach((b) => {
      b.classList.toggle('active', b.dataset.drive === state.fmDrive);
    });
    renderBreadcrumbs();

    const tbody = $('fm-tbody');
    if (!res.entries.length) {
      tbody.innerHTML = '<tr><td colspan="3" class="card-sub">当前目录为空。</td></tr>';
      return;
    }
    tbody.innerHTML = '';
    for (const e of res.entries) {
      const tr = document.createElement('tr');
      tr.innerHTML = `
        <td>
          <span class="file-name ${e.isDir ? 'dir' : ''}" data-fm-open="${escapeHtml(e.path)}" data-fm-isdir="${e.isDir ? '1' : '0'}">
            ${e.isDir ? '📁' : '📄'} ${escapeHtml(e.name)}
          </span>
          ${e.protected ? ' <span class="badge warn">系统保护</span>' : ''}
        </td>
        <td style="font-family:var(--mono);color:var(--muted)">${e.isDir ? 'DIR' : fmtSize(e.size)}</td>
        <td>
          <div class="row">
            ${!e.isDir ? `<button type="button" class="sm" data-fm-dl="${escapeHtml(e.relPath)}" data-fm-name="${escapeHtml(e.name)}">下载</button>` : ''}
            <button type="button" class="sm danger" data-fm-del="${escapeHtml(e.relPath)}" data-fm-path="${escapeHtml(e.path)}" ${e.protected ? 'disabled title="受保护系统文件禁止删除"' : ''}>删除</button>
          </div>
        </td>
      `;
      tbody.appendChild(tr);
    }
  } catch (err) {
    toast(`读取目录失败: ${err.message}`);
  }
}

// ---- Tab 5: A/B OTA Upgrade ----

function setSelectedOTAFile(file) {
  state.otaFile = file;
  $('ota-file-label').textContent = file
    ? `已选择: ${file.name} (${fmtSize(file.size)})`
    : '支持标准完整版与大屏精简版 .epu（上传至 1:/update/epass-universal.epu）';
  $('btn-ota-start').disabled = !(client.connected && file);
}

async function runOTAFlow() {
  if (!client.connected || !state.otaFile) return;
  if (!confirm(`确定上传「${state.otaFile.name}」并刷写到非活动 A/B 槽位吗？\n\n刷写期间请勿拔掉 USB 线。`)) return;

  const logEl = $('ota-log');
  const appendOta = (line) => {
    logEl.textContent += `\n${line}`;
    logEl.scrollTop = logEl.scrollHeight;
  };
  logEl.textContent = `[OTA] 准备上传 ${state.otaFile.name} (${fmtSize(state.otaFile.size)})…`;
  $('btn-ota-start').disabled = true;
  $('btn-ota-reboot').style.display = 'none';

  try {
    const data = new Uint8Array(await state.otaFile.arrayBuffer());
    setProgress('ota', true, 2, '创建 1:/update 目录…');
    await client.fileMkdir('update', true).catch(() => {});

    await client.filePut('update/epass-universal.epu', data, (done, total) => {
      const pct = total > 0 ? Math.round((done / total) * 80) : 80;
      setProgress('ota', true, pct, `正在上传固件 (${fmtSize(done)} / ${fmtSize(total)})…`);
    });
    appendOta('[OTA] 上传完成，开始执行 ota flash 1:/update/epass-universal.epu …');
    setProgress('ota', true, 85, '板端正在写入非活动槽并校验 CRC32（约需 15~40 秒）…');

    const res = await client.execCommand('ota flash 1:/update/epass-universal.epu', 120000);
    appendOta(res.stdout || '(命令执行完成)');
    if (res.stderr) appendOta(res.stderr);
    setProgress('ota', true, 100, 'OTA 写入完成！请点击「立即重启试启新固件」。');
    $('btn-ota-reboot').style.display = 'inline-flex';
    toast('OTA 刷写完成，可点击重启试启新固件');
    await refreshDeviceOverview();
  } catch (err) {
    appendOta(`[OTA 失败] ${err.message}`);
    setProgress('ota', false);
    toast(`OTA 升级失败: ${err.message}`);
  } finally {
    $('btn-ota-start').disabled = !(client.connected && state.otaFile);
  }
}

async function loadCloudUpdateManifest() {
  const box = $('ota-cloud-box');
  box.textContent = '正在拉取 update-manifest.json…';
  try {
    const url = applyMirror(`${GH_BASE}/releases/latest/download/update-manifest.json`);
    const resp = await fetch(url, { cache: 'no-store' });
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const m = await resp.json();
    const fwVer = (m.firmware && m.firmware.version) || '未知';
    const variants = (m.firmware && m.firmware.variants) || [];
    const relUrl = m.release_url || `${GH_BASE}/releases`;

    let html = `<div class="kv-grid" style="margin-bottom:10px">
      <div class="kv"><div class="k">云端最新固件版本</div><div class="v">${escapeHtml(fwVer)}</div></div>
      <div class="kv"><div class="k">发布时间</div><div class="v">${escapeHtml(m.published_at || '—')}</div></div>
    </div>`;
    for (const v of variants) {
      const asset = v.epu || v.bundle;
      const dlLink = asset && asset.url ? applyMirror(asset.url) : relUrl;
      html += `<div class="kv" style="margin-bottom:8px">
        <div class="row spread">
          <div>
            <strong>${escapeHtml(v.label || v.id)}</strong>
            <div class="card-sub">${escapeHtml(v.desc || '')}</div>
          </div>
          <a href="${escapeHtml(dlLink)}" target="_blank" rel="noopener">
            <button type="button" class="sm primary">下载 ${escapeHtml(asset ? asset.name : '固件包')} ↗</button>
          </a>
        </div>
      </div>`;
    }
    html += `<div class="card-sub">下载后解压出 <code>epass-universal.epu</code> 并拖入左侧即可通过 WebUSB 免拆机升级。</div>`;
    box.innerHTML = html;
  } catch (err) {
    box.innerHTML = `<div class="card-sub">拉取云端清单失败：${escapeHtml(err.message)}。可切换右上角镜像或直接前往 <a href="${GH_BASE}/releases" target="_blank" rel="noopener">GitHub Releases ↗</a> 下载最新固件包。</div>`;
  }
}

// ---- Tab 6: CLI ----

function appendCli(text) {
  const out = $('cli-output');
  out.textContent += (out.textContent ? '\n' : '') + text;
  out.scrollTop = out.scrollHeight;
}

async function runCliCommand(cmd) {
  const c = String(cmd || '').trim();
  if (!c) return;
  if (!client.connected) {
    toast('请先连接 WebUSB 设备');
    return;
  }
  appendCli(`$ ${c}`);
  try {
    const res = await client.execCommand(c, 15000);
    const body = [res.stdout, res.stderr].filter(Boolean).join('\n').trim();
    appendCli(body || '(OK)');
  } catch (err) {
    appendCli(`[错误] ${err.message}`);
  }
}

// ---- Wire Events & Bootstrap ----

function bindDropzone(zoneEl, inputEl, onFile) {
  zoneEl.addEventListener('click', () => inputEl.click());
  zoneEl.addEventListener('dragover', (e) => {
    e.preventDefault();
    zoneEl.classList.add('dragover');
  });
  zoneEl.addEventListener('dragleave', () => zoneEl.classList.remove('dragover'));
  zoneEl.addEventListener('drop', (e) => {
    e.preventDefault();
    zoneEl.classList.remove('dragover');
    const file = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
    if (file) onFile(file);
  });
  inputEl.addEventListener('change', () => {
    const file = inputEl.files && inputEl.files[0];
    if (file) onFile(file);
    inputEl.value = '';
  });
}

function init() {
  if (!EPMWebUSBClient.isSupported()) {
    $('compat-banner').style.display = 'flex';
    $('btn-connect').disabled = true;
  } else {
    navigator.usb.addEventListener('disconnect', (ev) => {
      if (client.device && ev.device === client.device) {
        disconnectDevice();
      }
    });
  }

  $('mirror-select').value = state.mirror;
  $('mirror-select').addEventListener('change', (e) => {
    state.mirror = e.target.value;
    localStorage.setItem('arkepass_web_mirror', state.mirror);
    toast(state.mirror ? `已切换加速镜像: ${state.mirror}` : '已切换为 GitHub 直连');
  });

  // Tabs
  document.querySelectorAll('.tab-btn').forEach((btn) => {
    btn.addEventListener('click', () => {
      const target = btn.dataset.tab;
      document.querySelectorAll('.tab-btn').forEach((b) => b.classList.toggle('active', b === btn));
      document.querySelectorAll('.panel').forEach((p) => p.classList.toggle('active', p.id === `tab-${target}`));
      if (target === 'apps' && state.appsCatalog.length === 0) loadCloudApps();
      if (target === 'operators' && state.opsCatalog.length === 0) loadCloudOperators();
      if (target === 'files' && client.connected) loadFileManagerDir(state.fmPath);
    });
  });

  // Topbar actions
  $('btn-connect').addEventListener('click', () => connectDevice(false));
  $('link-connect-any').addEventListener('click', (e) => {
    e.preventDefault();
    connectDevice(true);
  });
  $('btn-disconnect').addEventListener('click', () => disconnectDevice());
  $('btn-sync-time').addEventListener('click', () => syncDeviceTime(true));
  $('btn-refresh-overview').addEventListener('click', () => refreshDeviceOverview());

  // Remote & quick commands
  document.querySelectorAll('[data-cmd]').forEach((btn) => {
    btn.addEventListener('click', async () => {
      const cmd = btn.dataset.cmd;
      if (btn.dataset.confirm && !confirm(btn.dataset.confirm)) return;
      try {
        const res = await client.execCommand(cmd, 8000);
        toast(res.stdout ? res.stdout.trim().slice(0, 80) : `已执行: ${cmd}`);
      } catch (err) {
        toast(`指令失败: ${err.message}`);
      }
    });
  });

  // Apps tab
  $('btn-apps-refresh').addEventListener('click', () => loadCloudApps());
  document.querySelectorAll('#apps-target-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      state.appsTarget = b.dataset.target;
      document.querySelectorAll('#apps-target-seg button').forEach((x) => x.classList.toggle('active', x === b));
      renderAppsGrid();
    });
  });
  $('apps-grid').addEventListener('click', (e) => {
    const inst = e.target.closest('[data-app-install]');
    if (inst) installCloudApp(inst.dataset.appInstall);
    const uninst = e.target.closest('[data-app-uninstall]');
    if (uninst) uninstallCloudApp(uninst.dataset.appUninstall);
  });

  // Operators tab
  $('btn-ops-refresh').addEventListener('click', () => loadCloudOperators());
  document.querySelectorAll('#ops-target-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      state.opsTarget = b.dataset.target;
      document.querySelectorAll('#ops-target-seg button').forEach((x) => x.classList.toggle('active', x === b));
    });
  });
  $('ops-search').addEventListener('input', () => applyOperatorFilters());
  $('ops-faction-filter').addEventListener('change', () => applyOperatorFilters());
  $('ops-res-filter').addEventListener('change', () => applyOperatorFilters());
  $('btn-ops-prev').addEventListener('click', () => {
    if (state.opsPage > 1) {
      state.opsPage--;
      renderOperatorsPage();
    }
  });
  $('btn-ops-next').addEventListener('click', () => {
    state.opsPage++;
    renderOperatorsPage();
  });
  $('ops-grid').addEventListener('click', (e) => {
    const btn = e.target.closest('[data-op-push]');
    if (btn) pushCloudOperator(btn.dataset.opPush);
  });
  bindDropzone($('ops-dropzone'), $('ops-zip-input'), async (file) => {
    const ab = await file.arrayBuffer();
    const baseId = file.name.replace(/\.zip$/i, '');
    await pushOperatorZipBuffer('', ab, baseId);
  });

  // File manager tab
  document.querySelectorAll('#fm-drive-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      state.fmDrive = b.dataset.drive;
      state.fmPath = `${state.fmDrive}/`;
      if (client.connected) loadFileManagerDir(state.fmPath);
    });
  });
  $('btn-fm-refresh').addEventListener('click', () => loadFileManagerDir(state.fmPath));
  $('btn-fm-mkdir').addEventListener('click', async () => {
    const name = prompt('请输入要新建的文件夹名称：');
    if (!name || !name.trim()) return;
    try {
      const target = state.fmPath.endsWith('/') ? `${state.fmPath}${name.trim()}` : `${state.fmPath}/${name.trim()}`;
      const norm = normalizeEpmPath(target);
      await client.fileMkdir(norm.epmRelPath, true);
      toast(`已新建目录: ${norm.displayPath}`);
      await loadFileManagerDir(state.fmPath);
    } catch (err) {
      toast(`新建目录失败: ${err.message}`);
    }
  });
  $('btn-fm-upload').addEventListener('click', () => $('fm-upload-input').click());
  $('fm-upload-input').addEventListener('change', async () => {
    const files = Array.from($('fm-upload-input').files || []);
    $('fm-upload-input').value = '';
    if (!files.length || !client.connected) return;
    try {
      const normDir = normalizeEpmPath(state.fmPath);
      for (let i = 0; i < files.length; i++) {
        const f = files[i];
        const rel = normDir.epmRelPath ? `${normDir.epmRelPath}/${f.name}` : f.name;
        const data = new Uint8Array(await f.arrayBuffer());
        await client.filePut(rel, data, (done, total) => {
          const pct = total > 0 ? Math.round((done / total) * 100) : 100;
          setProgress('fm', true, pct, `上传 (${i + 1}/${files.length}) ${f.name} · ${fmtSize(done)}/${fmtSize(total)}`);
        });
      }
      setProgress('fm', false);
      toast(`已上传 ${files.length} 个文件`);
      await loadFileManagerDir(state.fmPath);
    } catch (err) {
      setProgress('fm', false);
      toast(`上传失败: ${err.message}`);
    }
  });
  $('fm-tbody').addEventListener('click', async (e) => {
    const openEl = e.target.closest('[data-fm-open]');
    if (openEl && openEl.dataset.fmIsdir === '1') {
      loadFileManagerDir(openEl.dataset.fmOpen);
      return;
    }
    const dlBtn = e.target.closest('[data-fm-dl]');
    if (dlBtn) {
      try {
        toast(`正在下载 ${dlBtn.dataset.fmName}…`);
        const bytes = await client.fileGet(dlBtn.dataset.fmDl);
        const blob = new Blob([bytes]);
        const url = URL.createObjectURL(blob);
        const a = document.createElement('a');
        a.href = url;
        a.download = dlBtn.dataset.fmName;
        a.click();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
      } catch (err) {
        toast(`下载失败: ${err.message}`);
      }
      return;
    }
    const delBtn = e.target.closest('[data-fm-del]');
    if (delBtn && !delBtn.disabled) {
      const dispPath = delBtn.dataset.fmPath;
      if (isProtectedEpmPath(dispPath)) {
        toast('受保护系统文件禁止删除');
        return;
      }
      if (!confirm(`确定删除 ${dispPath} 吗？`)) return;
      try {
        await client.fileDelete(delBtn.dataset.fmDel);
        toast(`已删除 ${dispPath}`);
        await loadFileManagerDir(state.fmPath);
      } catch (err) {
        toast(`删除失败: ${err.message}`);
      }
    }
  });

  // OTA tab
  bindDropzone($('ota-dropzone'), $('ota-file-input'), setSelectedOTAFile);
  $('btn-ota-start').addEventListener('click', () => runOTAFlow());
  $('btn-ota-reboot').addEventListener('click', async () => {
    if (!client.connected) return;
    await client.execCommand('reboot', 5000).catch(() => {});
    toast('已发送重启指令，请等待设备重新启动');
  });
  $('btn-ota-check-cloud').addEventListener('click', () => loadCloudUpdateManifest());

  // CLI tab
  document.querySelectorAll('[data-cli]').forEach((b) => {
    b.addEventListener('click', () => runCliCommand(b.dataset.cli));
  });
  $('btn-cli-clear').addEventListener('click', () => {
    $('cli-output').textContent = '';
  });
  $('cli-form').addEventListener('submit', (e) => {
    e.preventDefault();
    const inp = $('cli-input');
    const cmd = inp.value.trim();
    if (!cmd) return;
    state.cliHistory.unshift(cmd);
    state.cliHistIdx = -1;
    inp.value = '';
    runCliCommand(cmd);
  });
  $('cli-input').addEventListener('keydown', (e) => {
    if (e.key === 'ArrowUp' && state.cliHistory.length) {
      e.preventDefault();
      state.cliHistIdx = Math.min(state.cliHistory.length - 1, state.cliHistIdx + 1);
      $('cli-input').value = state.cliHistory[state.cliHistIdx];
    } else if (e.key === 'ArrowDown') {
      e.preventDefault();
      if (state.cliHistIdx > 0) {
        state.cliHistIdx--;
        $('cli-input').value = state.cliHistory[state.cliHistIdx];
      } else {
        state.cliHistIdx = -1;
        $('cli-input').value = '';
      }
    }
  });

  updateConnectionUI();
  loadCloudApps();
}

document.addEventListener('DOMContentLoaded', init);
