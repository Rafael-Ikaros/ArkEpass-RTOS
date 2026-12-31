import { EPMWebUSBClient, normalizeEpmPath, isProtectedEpmPath } from './epm-webusb.js';
import { FELWebUSBClient, parseEPU, defaultSwapBRForScreen, buildThemePackTPK1, isValidThemeID } from './fel-webusb.js';

if (typeof window !== 'undefined' && window.location && window.location.pathname === '/wiki') {
  window.location.replace('/wiki/' + window.location.search + window.location.hash);
}

const REPO = 'Rafael-Ikaros/ArkEpass-RTOS';
const OFFICIAL_HUB_BASE = 'https://ep.ikarosr.top';
const HUB_FAST_TIMEOUT_MS = 3500;
const RAW_BASE = `https://raw.githubusercontent.com/${REPO}`;
const GH_API_LATEST = `https://api.github.com/repos/${REPO}/releases/latest`;
const GH_RELEASES_PAGE = `https://github.com/${REPO}/releases`;
const FALLBACK_MIRRORS = ['https://gh-proxy.com/'];
const OPS_PAGE_SIZE = 24;
const TELEMETRY_SERIAL_RE = /^[A-Za-z0-9._-]{4,64}$/;

const OFFICIAL_THEMES = [
  { id: 'rhine', index: 0, name: '莱茵生命', sub: 'RHINE LAB', accent: '#E8722A', bg: '#F3EDE2', dark: false, egg: '克丽斯腾' },
  { id: 'prts', index: 1, name: '明日方舟 PRTS', sub: 'PRTS OS', accent: '#23ADE5', bg: '#0A0D13', dark: true, egg: '普瑞赛斯' },
  { id: 'endfield', index: 2, name: '明日方舟：终末地', sub: 'ENDFIELD', accent: '#E0B800', bg: '#ECEEF1', dark: false, egg: '佩丽卡' },
  { id: 'starrail', index: 3, name: '崩坏：星穹铁道', sub: 'STAR RAIL', accent: '#E6C775', bg: '#0D1326', dark: true, egg: '开拓星神' },
  { id: 'zzz', index: 4, name: '绝区零', sub: 'H.D.D.', accent: '#C8F900', bg: '#141518', dark: true, egg: '挽昼' },
  { id: 'genshin', index: 5, name: '原神', sub: 'TEYVAT', accent: '#B89862', bg: '#F5F3EE', dark: false, egg: '天理维系者' },
  { id: 'eva', index: 6, name: '新世纪福音战士 · NERV', sub: 'NERV // MAGI', accent: '#FF7A00', bg: '#0A0B0E', dark: true, egg: '初号机觉醒' },
];

const THEME_PACK_FILES = [
  'boot_logo.png', 'intro.mp4', 'quick_intro.mp4', 'loop.mp4',
  'intro.jpg', 'easter_egg.jpg', 'epconfig.json', 'theme.json',
];

const BUILTIN_APP_NAMES = {
  quick_start: '快速上手',
  system_maintenance: '系统维护',
  fido_key: '物理安全密钥',
  video_player: '视频播放器',
  image_viewer: '图片查看器',
  ebook_reader: '电子书阅读器',
  usb_cast: 'USB 副屏投屏',
  pc_monitor: '电脑性能监控',
  bilibili: 'bilibili',
  bambu_panel: '拓竹副屏',
  flappy_bird: 'Flappy Bird',
  game_2048: '2048',
  snake: '贪吃蛇',
  tetris: '俄罗斯方块',
  epniccc: 'EP-NICCC',
  lilith_pet: '莉莉丝桌宠',
};

const TAB_META = {
  overview: { code: '01 //', title: '设备概览' },
  operators: { code: '02 //', title: '干员素材' },
  apps: { code: '03 //', title: '应用商店' },
  themes: { code: '04 //', title: '主题外观' },
  files: { code: '05 //', title: '文件管理' },
  flash: { code: '06 //', title: '固件刷机' },
  wifi: { code: '07 //', title: 'Wi-Fi 配网' },
  cli: { code: '08 //', title: '工具终端' },
};

const client = new EPMWebUSBClient();
const felClient = new FELWebUSBClient();

const state = {
  activeTab: 'overview',
  webTheme: (typeof localStorage !== 'undefined' && localStorage.getItem('arkepass_web_theme')) || 'prts',
  mirror: OFFICIAL_HUB_BASE,
  sameOriginHub: null,
  hubReleases: [],
  selectedReleaseTag: '',
  fwVariant: 'standard', // 'standard' | 'lite'
  devInfo: null,
  felInfo: null,
  felUITheme: 1,
  felThemeId: 'prts',
  felCustomThemes: new Map(), // id -> { id, name, accent, sub, files: Array<{name, bytes}> }
  deviceTheme: -1,
  deviceThemeId: '',
  themesCatalog: [],
  themesStoreLoaded: false,
  appsTarget: 'flash',
  opsTarget: 'flash',
  appsCatalog: [],
  appPackSel: {},   // slug -> Set<packId>
  appPacksOpen: {}, // slug -> boolean
  installedAppsFlash: new Set(),
  installedAppsSD: new Set(),
  deviceAppSlugs: new Set(),
  localOperators: [],
  opsCatalog: [],
  opsFiltered: [],
  opsPage: 1,
  fmDrive: '1:',
  fmPath: '1:/',
  fmMetaCache: new Map(),
  fmThumbCache: new Map(),
  fmLoadSeq: 0,
  loadedFw: null, // { name, bytes, pkg }
  snapBlobUrl: null,
  livePreview: {
    unsupported: false,
    inFlight: false,
    hasFrame: false,
    lastSeq: 0,
    lastW: 0,
    lastH: 0,
  },
  opModal: {
    open: false,
    running: false,
    pendingDecision: null,
  },
  hubConfig: null, // /api/v1/config.json payload (same-origin or remote OFFICIAL_HUB_BASE)
  subModal: {
    open: false,
    mode: 'form', // 'form' | 'status'
    kind: 'operators', // 'operators' | 'themes'
    file: null,
    fileBlob: null,
    fileName: '',
    precheckOk: false,
    uploading: false,
    previewObjectUrl: null,
    previewBlob: null,
    previewName: '',
    turnstileWidgetId: null,
    turnstileToken: '',
    turnstileScriptLoading: null,
  },
  cliHistory: [],
  cliHistIdx: -1,
};

function quoteCliArg(s) {
  const str = String(s ?? '');
  if (!str) return '""';
  if (/[\s"'\\]/.test(str)) {
    return `"${str.replace(/\\/g, '\\\\').replace(/"/g, '\\"')}"`;
  }
  return str;
}

const $ = (id) => (typeof document !== 'undefined' ? document.getElementById(id) : null);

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

function isHttpUrl(raw) {
  const s = String(raw || '').trim().toLowerCase();
  return s.startsWith('http://') || s.startsWith('https://');
}

function isHubMirror(prefix) {
  const p = String(prefix || '').trim().replace(/\/+$/, '');
  if (!p || !isHttpUrl(p)) return false;
  try {
    const parsed = new URL(p);
    if (parsed.pathname && parsed.pathname !== '/') return false;
    const host = parsed.hostname.toLowerCase();
    if (
      host === 'gh-proxy.com' || host.endsWith('.gh-proxy.com') ||
      host === 'ghproxy.com' || host.endsWith('.ghproxy.com') ||
      host === 'ghproxy.net' || host === 'mirror.ghproxy.com' || host === 'ghp.ci'
    ) {
      return false;
    }
    return true;
  } catch {
    return false;
  }
}

// Returns '' for same-origin Hub, or OFFICIAL_HUB_BASE for remote official Hub.
function resolveActiveHubBase() {
  if (state.sameOriginHub) {
    return '';
  }
  return OFFICIAL_HUB_BASE.replace(/\/+$/, '');
}

async function fetchWithTimeout(url, opts = {}, timeoutMs = HUB_FAST_TIMEOUT_MS) {
  if (typeof AbortController === 'undefined' || !timeoutMs) {
    return fetch(url, opts);
  }
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), timeoutMs);
  try {
    return await fetch(url, { ...opts, signal: ctrl.signal });
  } finally {
    clearTimeout(timer);
  }
}

async function discoverSameOriginHub() {
  if (typeof window === 'undefined' || !window.location || !/^https?:$/i.test(window.location.protocol)) {
    return null;
  }
  try {
    const resp = await fetchWithTimeout('/api/v1/config.json', { cache: 'no-store' }, 2500);
    if (resp.ok) {
      const data = await resp.json();
      if (data && data.schema === 1 && data.manifest_url) {
        state.sameOriginHub = data;
        state.hubConfig = data;
        return data;
      }
    }
  } catch {
    // Not hosted on self-hosted Hub; try remote official Hub config below.
  }
  try {
    const remoteBase = OFFICIAL_HUB_BASE.replace(/\/+$/, '');
    const resp = await fetchWithTimeout(`${remoteBase}/api/v1/config.json`, { cache: 'no-store' }, HUB_FAST_TIMEOUT_MS);
    if (resp.ok) {
      const data = await resp.json();
      if (data && data.schema === 1) {
        state.hubConfig = data;
        return data;
      }
    }
  } catch {
    // Official Hub unreachable; gracefully degrade.
  }
  return null;
}

function applyMirrorWithPrefix(rawURL, prefix) {
  const u = String(rawURL || '').trim();
  const p = String(prefix || '').trim();
  if (!u || !p || isHubMirror(p)) return u;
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

function applyMirror(rawURL) {
  return applyMirrorWithPrefix(rawURL, state.mirror);
}

function resolveStoreAssetUrl(branch, relOrUrl, explicitUrl = '') {
  const direct = String(explicitUrl || '').trim();
  if (isHttpUrl(direct)) return applyMirror(direct);
  const rel = String(relOrUrl || '').trim();
  if (!rel) return '';
  if (isHttpUrl(rel)) return applyMirror(rel);
  return applyMirror(`${RAW_BASE}/${branch}/${rel.replace(/^\/+/, '')}`);
}

async function fetchStoreIndexJson(storeKind, branchName) {
  const hubBase = resolveActiveHubBase();
  if (hubBase !== null) {
    try {
      const resp = await fetchWithTimeout(`${hubBase}/api/v1/store/${storeKind}/index.json`, { cache: 'no-store' }, HUB_FAST_TIMEOUT_MS);
      if (resp.ok) {
        const data = await resp.json();
        if (data && typeof data === 'object') return data;
      }
    } catch {
      // Seamless fallback to GitHub raw & public mirrors.
    }
  }

  const rawUrl = `${RAW_BASE}/${branchName}/index.json`;
  const candidates = [];
  for (const m of FALLBACK_MIRRORS) {
    const u = applyMirrorWithPrefix(rawUrl, m);
    if (!candidates.includes(u)) candidates.push(u);
  }
  if (!candidates.includes(rawUrl)) candidates.push(rawUrl);
  let lastErr = null;
  for (const u of candidates) {
    try {
      const resp = await fetch(u, { cache: 'no-store' });
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      return await resp.json();
    } catch (err) {
      lastErr = err;
    }
  }
  throw lastErr || new Error(`拉取 ${branchName}/index.json 失败`);
}

function reportWebEpmTelemetry(devInfo, fwVersion = '') {
  if (!devInfo || !devInfo.serial) return;
  const serial = String(devInfo.serial).trim();
  if (!TELEMETRY_SERIAL_RE.test(serial)) return;
  const fw = String(fwVersion || devInfo.kernel || '').trim();
  const dedupKey = `arkepass_tel:${serial}:${fw}`;
  try {
    if (typeof sessionStorage !== 'undefined' && sessionStorage.getItem(dedupKey)) {
      return;
    }
  } catch {
    // Ignore restricted sessionStorage.
  }

  const hubBase = state.sameOriginHub
    ? ''
    : (isHubMirror(state.mirror) ? String(state.mirror).trim().replace(/\/+$/, '') : OFFICIAL_HUB_BASE.replace(/\/+$/, ''));
  const endpoint = `${hubBase}/api/v1/telemetry/device`;
  const payload = {
    serial,
    fw_version: fw,
    hw_model: String(devInfo.model || '').trim(),
    screen_type: String(devInfo.screen || '').trim(),
    active_theme_id: String(state.deviceThemeId || '').trim(),
    client_type: 'webusb',
    client_version: 'web',
  };
  try {
    if (typeof sessionStorage !== 'undefined') {
      sessionStorage.setItem(dedupKey, '1');
    }
  } catch {
    // Ignore restricted sessionStorage.
  }
  fetch(endpoint, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload),
    keepalive: true,
  }).catch(() => {});
}

function reportWebFelTelemetry({ serial, fwVersion = '', hwModel = '', screenType = '', activeThemeId = '' } = {}) {
  const ser = String(serial || '').trim();
  if (!TELEMETRY_SERIAL_RE.test(ser)) return false;
  const hubBase = state.sameOriginHub
    ? ''
    : (isHubMirror(state.mirror) ? String(state.mirror).trim().replace(/\/+$/, '') : OFFICIAL_HUB_BASE.replace(/\/+$/, ''));
  const endpoint = `${hubBase}/api/v1/telemetry/device`;
  const payload = {
    serial: ser,
    fw_version: String(fwVersion || '').trim(),
    hw_model: String(hwModel || '').trim(),
    screen_type: String(screenType || '').trim(),
    active_theme_id: String(activeThemeId || '').trim(),
    client_type: 'webusb-fel',
    client_version: 'web',
  };
  fetch(endpoint, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload),
    keepalive: true,
  }).catch(() => {});
  return true;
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

function escapeHtml(s) {
  return String(s || '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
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

// ---- Exported Pure Parsers (verified against real firmware CLI outputs) ----

export function parseOTAStatusText(text) {
  const raw = String(text || '');
  const out = {
    available: raw.includes('OTA A/B Status') || raw.includes('booted=Slot'),
    soc: '',
    bootedSlot: '—',
    activeSlot: '—',
    confirmedSlot: '—',
    trialPending: false,
    triesLeft: 0,
    rolledBack: false,
    slotA: '—',
    slotB: '—',
    slotAValid: false,
    slotBValid: false,
  };
  const mSoc = raw.match(/SoC=([^)]+)\)/);
  if (mSoc) out.soc = mSoc[1].trim();
  const mBoot = raw.match(/booted=Slot\s+([AB])/i);
  if (mBoot) out.bootedSlot = `Slot ${mBoot[1].toUpperCase()}`;
  const mAct = raw.match(/active=Slot\s+([AB])/i);
  if (mAct) out.activeSlot = `Slot ${mAct[1].toUpperCase()}`;
  const mConf = raw.match(/confirmed=Slot\s+([AB])/i);
  if (mConf) out.confirmedSlot = `Slot ${mConf[1].toUpperCase()}`;
  const mTrial = raw.match(/trial=(\d+)/i);
  if (mTrial) out.trialPending = mTrial[1] === '1';
  const mTries = raw.match(/tries_left=(\d+)/i);
  if (mTries) out.triesLeft = Number(mTries[1]);
  const mRoll = raw.match(/rolled_back=(\d+)/i);
  if (mRoll) out.rolledBack = mRoll[1] === '1';

  const mA = raw.match(/Slot A:\s*(VALID|EMPTY)\s*\(([^)]*)\)/i);
  if (mA) {
    out.slotAValid = mA[1].toUpperCase() === 'VALID';
    out.slotA = out.slotAValid ? (mA[2].trim() || 'VALID') : 'EMPTY';
  }
  const mB = raw.match(/Slot B:\s*(VALID|EMPTY)\s*\(([^)]*)\)/i);
  if (mB) {
    out.slotBValid = mB[1].toUpperCase() === 'VALID';
    out.slotB = out.slotBValid ? (mB[2].trim() || 'VALID') : 'EMPTY';
  }
  return out;
}

export function parseBatteryText(text) {
  const raw = String(text || '');
  const mVolt = raw.match(/voltage=(\d+)\s*mV/i);
  const mPct = raw.match(/pct=(-?\d+)%/i);
  const mPres = raw.match(/present=(\d)/i);
  const mChrg = raw.match(/charging=(\d)/i);
  if (!mVolt && !mPct) return { valid: false, label: '—' };
  const present = mPres ? mPres[1] === '1' : true;
  const charging = mChrg ? mChrg[1] === '1' : false;
  const mv = mVolt ? Number(mVolt[1]) : 0;
  const pct = mPct ? Number(mPct[1]) : 0;
  if (!present) {
    return { valid: true, present: false, mv, pct, charging, label: `USB 供电 (${mv} mV)` };
  }
  return {
    valid: true,
    present: true,
    mv,
    pct,
    charging,
    label: `${pct}% · ${(mv / 1000).toFixed(2)}V${charging ? ' ⚡充电中' : ''}`,
  };
}

export function parseWifiScanText(text) {
  const aps = [];
  const re = /\[\s*(\d+)\]\s+ch=\s*(\d+)\s+rssi=\s*(-?\d+)\s+(\S+)\s+([0-9A-Fa-f:]{17})\s+(.*)$/;
  for (const line of String(text || '').split('\n')) {
    const m = line.match(re);
    if (!m) continue;
    const ssid = m[6].trim();
    aps.push({
      index: Number(m[1]),
      channel: Number(m[2]),
      rssi: Number(m[3]),
      security: m[4].trim(),
      bssid: m[5].trim(),
      ssid,
      hidden: !ssid || ssid === '<hidden>',
    });
  }
  return aps;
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

export async function extractZipRawEntries(arrayBuffer) {
  const u8 = arrayBuffer instanceof Uint8Array ? arrayBuffer : new Uint8Array(arrayBuffer);
  const view = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  const decoder = new TextDecoder();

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
  return rawFiles;
}

async function parseOperatorZip(arrayBuffer) {
  const rawFiles = await extractZipRawEntries(arrayBuffer);
  if (rawFiles.length === 0) {
    throw new Error('ZIP 压缩包内没有有效文件');
  }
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

  if (!files.some((f) => f.rel.toLowerCase() === 'epconfig.json')) {
    throw new Error('压缩包内未找到 epconfig.json（须位于根目录或单一顶层子目录内）');
  }
  // Upload all media/image assets first and epconfig.json strictly last as an atomic commit marker.
  files.sort((a, b) => {
    const aCfg = a.rel.toLowerCase() === 'epconfig.json' || a.rel.toLowerCase().endsWith('/epconfig.json');
    const bCfg = b.rel.toLowerCase() === 'epconfig.json' || b.rel.toLowerCase().endsWith('/epconfig.json');
    if (aCfg !== bCfg) return aCfg ? 1 : -1;
    return a.rel.localeCompare(b.rel);
  });
  return { files, suggestedId };
}

// ---- Recursive Safe Directory Delete (fixes FatFs f_unlink on non-empty dirs) ----

async function deletePathRecursive(rawOrRelPath, isDirHint = null) {
  const norm = normalizeEpmPath(rawOrRelPath);
  if (isProtectedEpmPath(norm.displayPath) || !norm.epmRelPath || norm.epmRelPath === 'sd') {
    throw new Error(`受保护系统路径禁止删除: ${norm.displayPath}`);
  }

  let isDir = isDirHint;
  if (isDir === null) {
    try {
      const st = await client.fileStat(norm.epmRelPath);
      isDir = st.isDir;
    } catch {
      isDir = false;
    }
  }

  if (isDir) {
    const listed = await client.fileList(norm.displayPath);
    for (const f of listed.files) {
      const childDisp = `${norm.displayPath}/${f}`;
      if (isProtectedEpmPath(childDisp)) {
        throw new Error(`目录内含受保护系统文件: ${childDisp}`);
      }
      await client.fileDelete(`${norm.epmRelPath}/${f}`);
    }
    for (const d of listed.dirs) {
      await deletePathRecursive(`${norm.displayPath}/${d}`, true);
    }
  }
  await client.fileDelete(norm.epmRelPath);
}

// ---- Connection & UI State ----

function isDeviceSdOnly(d = state.devInfo) {
  return Boolean(d && d.sdMounted && !(Number(d.nandTotalBytes || 0) > 0));
}

function applyPureSdModeDefaults(d = state.devInfo) {
  if (!isDeviceSdOnly(d)) return;
  let changed = false;
  if (state.appsTarget !== 'sd') {
    state.appsTarget = 'sd';
    changed = true;
  }
  if (state.opsTarget !== 'sd') {
    state.opsTarget = 'sd';
    changed = true;
  }
  if (!state.fmPath || String(state.fmPath).startsWith('1:/')) {
    state.fmPath = '0:/';
  }
  if (typeof document !== 'undefined') {
    document.querySelectorAll('#apps-target-seg button').forEach((x) => {
      x.classList.toggle('active', x.dataset.target === 'sd');
    });
    document.querySelectorAll('#ops-target-seg button').forEach((x) => {
      x.classList.toggle('active', x.dataset.target === 'sd');
    });
  }
  if (changed) {
    renderAppsGrid();
  }
}

function updateConnectionUI() {
  const on = client.connected;
  $('btn-connect').style.display = on ? 'none' : 'inline-flex';
  $('btn-disconnect').style.display = on ? 'inline-flex' : 'none';

  const epmOnlyIds = [
    'btn-sync-time', 'btn-mob-sync-time', 'btn-ov-sync-time', 'btn-refresh-overview', 'btn-snap',
    'rng-brightness', 'btn-apply-brightness', 'sel-usb-mode', 'btn-switch-usb',
    'btn-apps-list-dev', 'btn-app-stop', 'btn-dbg-install',
    'btn-local-ops-refresh', 'btn-prts-reload',
    'btn-theme-query', 'btn-theme-import-zip', 'btn-theme-push-all',
    'btn-wifi-status', 'btn-wifi-scan', 'wifi-ssid', 'wifi-pass',
    'btn-wifi-connect', 'btn-wifi-disconnect', 'btn-wifi-clear',
    'btn-fm-refresh', 'btn-fm-mkdir', 'btn-fm-upload',
    'cli-input', 'btn-cli-send',
  ];
  for (const id of epmOnlyIds) {
    const el = $(id);
    if (el) el.disabled = !on;
  }
  document.querySelectorAll('[data-cmd], [data-cli], [data-fm-jump], [data-theme-apply], [data-theme-push]').forEach((btn) => {
    btn.disabled = !on;
  });

  if ($('btn-ota-start')) $('btn-ota-start').disabled = !(on && state.loadedFw);
  updateFelUI();

  const pill = $('side-conn-pill');
  const pillTxt = $('side-conn-txt');
  if (!on || !state.devInfo) {
    if (pill) pill.classList.remove('online');
    if (pillTxt) pillTxt.textContent = 'OFFLINE';
    if ($('st-conn')) {
      $('st-conn').textContent = '未连接';
      $('st-conn').style.color = 'var(--muted)';
    }
    if ($('st-serial')) $('st-serial').textContent = '—';
    if ($('st-model')) $('st-model').textContent = '—';
    if ($('st-battery')) $('st-battery').textContent = '—';
    if ($('st-storage')) $('st-storage').textContent = '—';
    if ($('local-ops-badge')) $('local-ops-badge').textContent = '未连接';
    return;
  }

  const d = state.devInfo;
  applyPureSdModeDefaults(d);
  if (pill) pill.classList.add('online');
  if (pillTxt) pillTxt.textContent = d.serial ? `EPM · ${d.serial.slice(-8)}` : 'EPM ONLINE';
  if ($('st-conn')) {
    $('st-conn').textContent = 'EPM 已连接';
    $('st-conn').style.color = 'var(--ok)';
  }
  $('st-serial').textContent = d.serial || '—';
  $('st-model').textContent = [d.model, d.screen].filter(Boolean).join(' · ') || 'ArkEPass';
  const flashTxt = d.nandTotalBytes
    ? `Flash ${fmtSize(d.nandFreeBytes)}/${fmtSize(d.nandTotalBytes)}`
    : 'Flash —';
  const sdTxt = d.sdMounted
    ? ` · TF ${fmtSize(d.sdFreeBytes)}/${fmtSize(d.sdTotalBytes)}`
    : ' · 无 TF';
  $('st-storage').textContent = flashTxt + sdTxt;
  updateLivePreviewUI();
}

function updateFelUI() {
  const felOn = felClient.connected;
  const badge = $('fel-conn-badge');
  if (badge) {
    if (felOn && state.felInfo) {
      const serTag = state.felInfo.serial ? ` · ${state.felInfo.serial}` : '';
      badge.textContent = `FEL 已连接 · ${state.felInfo.socName}${serTag}`;
      badge.className = 'badge ok';
    } else if (felOn) {
      badge.textContent = 'FEL 已连接 (1F3A:EFE8)';
      badge.className = 'badge ok';
    } else {
      badge.textContent = '未连接 FEL (1F3A:EFE8)';
      badge.className = 'badge warn';
    }
  }
  if ($('btn-fel-reset')) $('btn-fel-reset').disabled = !felOn;
  if ($('btn-fel-disconnect')) $('btn-fel-disconnect').style.display = felOn ? 'inline-flex' : 'none';
  if ($('btn-fel-flash')) {
    $('btn-fel-flash').disabled = !(felOn && state.loadedFw && state.loadedFw.pkg && state.loadedFw.pkg.isEPU);
  }
}

async function syncDeviceTime(manual = false) {
  if (!client.connected) return;
  const { cmd, display } = formatTimeSyncCommand(new Date());
  try {
    const res = await client.execCommand(cmd, 4000);
    if (res.stdout && res.stdout.toLowerCase().includes('unknown command')) {
      if (manual) toast('当前固件暂不支持 time set 校时指令');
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

// ---- Tab 1: Overview, On-Demand Single Screenshot (Zero-Flash Preferred) & Quick Controls ----

let liveImageData = null;

function updateLivePreviewUI(statusText = null, badgeClass = null) {
  const lp = state.livePreview;
  const badge = $('snap-live-badge');
  const saveBtn = $('btn-snap-save');
  const snapBtn = $('btn-snap');

  const on = client.connected;
  if (snapBtn) {
    snapBtn.disabled = !on || lp.inFlight;
    snapBtn.textContent = lp.inFlight ? '截图中…' : '截取当前画面';
  }
  if (saveBtn) {
    saveBtn.disabled = !lp.hasFrame;
  }

  if (!badge) return;
  if (statusText !== null) {
    badge.textContent = statusText;
    badge.className = `badge ${badgeClass || ''}`.trim();
    return;
  }
  if (!on) {
    badge.textContent = '未连接';
    badge.className = 'badge';
  } else if (lp.inFlight) {
    badge.textContent = '截图中…';
    badge.className = 'badge info';
  } else if (lp.hasFrame && lp.lastW > 0 && lp.lastH > 0) {
    badge.textContent = `已截取 · ${lp.lastW}×${lp.lastH}`;
    badge.className = 'badge ok';
  } else if (lp.hasFrame) {
    badge.textContent = '已截取';
    badge.className = 'badge ok';
  } else if (lp.unsupported) {
    badge.textContent = '兼容模式';
    badge.className = 'badge warn';
  } else {
    badge.textContent = '就绪 · 按需单次';
    badge.className = 'badge info';
  }
}

function renderRgb565ToCanvas(canvas, width, height, pixels) {
  if (!canvas) return;
  if (canvas.width !== width || canvas.height !== height) {
    canvas.width = width;
    canvas.height = height;
    liveImageData = null;
  }
  const ctx = canvas.getContext('2d', { alpha: false });
  if (!ctx) return;
  if (!liveImageData || liveImageData.width !== width || liveImageData.height !== height) {
    liveImageData = ctx.createImageData(width, height);
  }
  const dst = liveImageData.data;
  const count = width * height;
  for (let i = 0; i < count; i++) {
    const lo = pixels[i * 2];
    const hi = pixels[i * 2 + 1];
    const c565 = lo | (hi << 8);
    const r5 = (c565 >> 11) & 0x1f;
    const g6 = (c565 >> 5) & 0x3f;
    const b5 = c565 & 0x1f;
    const off = i * 4;
    dst[off] = (r5 << 3) | (r5 >> 2);
    dst[off + 1] = (g6 << 2) | (g6 >> 4);
    dst[off + 2] = (b5 << 3) | (b5 >> 2);
    dst[off + 3] = 255;
  }
  ctx.putImageData(liveImageData, 0, 0);
}

function resetSnapshotView() {
  const lp = state.livePreview;
  lp.inFlight = false;
  lp.hasFrame = false;
  lp.lastSeq = 0;
  lp.lastW = 0;
  lp.lastH = 0;
  lp.unsupported = false;
  if ($('snap-canvas')) $('snap-canvas').style.display = 'none';
  if ($('snap-img')) $('snap-img').style.display = 'none';
  if ($('snap-placeholder')) {
    $('snap-placeholder').style.display = '';
    $('snap-placeholder').textContent = '连接 EPM 设备后点击「截取当前画面」按需获取单帧';
  }
  if ($('snap-meta')) {
    $('snap-meta').textContent = '按需单次截屏（优先纯内存 EPM_MSG_SCREEN_FRAME，零闪存写入）';
  }
  updateLivePreviewUI();
}

function savePreviewPng() {
  const lp = state.livePreview;
  if (!lp.hasFrame) {
    toast('当前暂无可保存的画面帧');
    return;
  }
  const now = new Date();
  const pad = (n) => String(n).padStart(2, '0');
  const fname = `arkepass_${now.getFullYear()}${pad(now.getMonth() + 1)}${pad(now.getDate())}_${pad(now.getHours())}${pad(now.getMinutes())}${pad(now.getSeconds())}.png`;

  const triggerDownload = (blob) => {
    if (!blob) return;
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = fname;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    toast(`已保存 PNG: ${fname}`);
  };

  const canvas = $('snap-canvas');
  if (canvas && canvas.style.display !== 'none' && canvas.width > 0 && canvas.height > 0) {
    canvas.toBlob(triggerDownload, 'image/png');
    return;
  }

  const img = $('snap-img');
  if (img && img.naturalWidth > 0 && img.naturalHeight > 0) {
    const tmp = document.createElement('canvas');
    tmp.width = img.naturalWidth;
    tmp.height = img.naturalHeight;
    const ctx = tmp.getContext('2d');
    if (ctx) {
      ctx.drawImage(img, 0, 0);
      tmp.toBlob(triggerDownload, 'image/png');
    }
  }
}

async function captureScreenshot(silent = false) {
  const lp = state.livePreview;
  if (!client.connected || lp.inFlight) return;
  lp.inFlight = true;
  updateLivePreviewUI('截图中…', 'info');
  const meta = $('snap-meta');

  try {
    // 1. Prefer single-shot zero-flash EPM_MSG_SCREEN_FRAME (31)
    if (!lp.unsupported) {
      const isBigScreen = Boolean(
        state.devInfo && /800|1280|b0\.?1|lcd10/i.test(`${state.devInfo.display || ''} ${state.devInfo.screen || ''} ${state.devInfo.model || ''}`)
      );
      const reqW = isBigScreen ? 200 : 180;
      const reqH = 320;
      if (!silent && meta) meta.textContent = '正在请求纯内存单次截屏 (EPM_MSG_SCREEN_FRAME)…';
      try {
        const frame = await client.captureLiveFrame(reqW, reqH, 6000);
        const canvas = $('snap-canvas');
        if (canvas) {
          renderRgb565ToCanvas(canvas, frame.width, frame.height, frame.pixels);
          canvas.style.display = 'block';
        }
        if ($('snap-img')) $('snap-img').style.display = 'none';
        if ($('snap-placeholder')) $('snap-placeholder').style.display = 'none';
        lp.hasFrame = true;
        lp.lastSeq = frame.seq;
        lp.lastW = frame.width;
        lp.lastH = frame.height;
        const ts = new Date().toLocaleTimeString();
        if (meta) {
          meta.textContent = `单次内存截屏 · ${frame.width}×${frame.height} RGB565 · #${frame.seq} · 零闪存写入 · ${ts}`;
        }
        return;
      } catch (err) {
        if (err && err.unsupported) {
          lp.unsupported = true;
        } else {
          throw err;
        }
      }
    }

    // 2. Fallback for legacy firmware: CLI screenshot -> BMP -> delete temp file
    if (!silent && meta) meta.textContent = '旧固件不支持内存抓帧，正在使用 CLI 截屏…';
    const res = await client.execCommand('screenshot 1:/_web_snap.bmp', 8000);
    if (res.stdout && /fail|err|unknown/i.test(res.stdout)) {
      throw new Error(res.stdout.trim());
    }
    const bytes = await client.fileGet('_web_snap.bmp');
    await client.fileDelete('_web_snap.bmp').catch(() => {});
    const blob = new Blob([bytes], { type: 'image/bmp' });
    if (state.snapBlobUrl) URL.revokeObjectURL(state.snapBlobUrl);
    state.snapBlobUrl = URL.createObjectURL(blob);
    const img = $('snap-img');
    if (img) {
      img.src = state.snapBlobUrl;
      img.style.display = 'block';
    }
    if ($('snap-canvas')) $('snap-canvas').style.display = 'none';
    if ($('snap-placeholder')) $('snap-placeholder').style.display = 'none';
    lp.hasFrame = true;
    lp.lastW = 0;
    lp.lastH = 0;
    const ts = new Date().toLocaleTimeString();
    if (meta) meta.textContent = `旧固件兼容截屏：${ts} · ${fmtSize(bytes.length)}`;
  } catch (err) {
    if (meta) meta.textContent = `截屏失败：${err.message}`;
    if (!silent) toast(`截屏失败: ${err.message}`);
  } finally {
    lp.inFlight = false;
    updateLivePreviewUI();
  }
}

async function refreshDeviceOverview() {
  if (!client.connected) return;
  try {
    state.devInfo = await client.devInfo();
    updateConnectionUI();

    const [otaRes, batRes, cfgRes] = await Promise.all([
      client.execCommand('ota status', 5000).catch(() => ({ stdout: '' })),
      client.execCommand('bat', 4000).catch(() => ({ stdout: '' })),
      client.execCommand('syscfg', 4000).catch(() => ({ stdout: '' })),
    ]);

    const otaTxt = (otaRes.stdout || '').trim() || '(无输出)';
    $('ov-ota-raw').textContent = otaTxt;
    const ota = parseOTAStatusText(otaTxt);
    $('ov-ota-slot').textContent = ota.bootedSlot;
    $('ov-ota-conf').textContent = ota.available
      ? `${ota.confirmedSlot} · ${ota.trialPending ? `试启中(${ota.triesLeft})` : '已确认'}`
      : '—';
    $('ov-ota-a').textContent = ota.slotA;
    $('ov-ota-b').textContent = ota.slotB;
    const runningFw = (ota.bootedSlot === 'Slot B' ? ota.slotB : ota.slotA);
    if (state.devInfo && state.devInfo.serial) {
      reportWebEpmTelemetry(state.devInfo, runningFw && runningFw !== '—' && runningFw !== 'EMPTY' ? runningFw : '');
    }

    const bat = parseBatteryText(batRes.stdout);
    $('st-battery').textContent = bat.label;

    const mBright = (cfgRes.stdout || '').match(/bright=(-?\d+)/i);
    if (mBright) {
      const b = Math.max(1, Math.min(9, Number(mBright[1]) || 6));
      $('rng-brightness').value = String(b);
      $('lbl-brightness').textContent = `${b} / 9`;
    }
  } catch (err) {
    toast(`刷新设备状态失败: ${err.message}`);
  }
}

async function connectDevice(allowAny = false) {
  try {
    await client.connect({ allowAny });
    resetSnapshotView();
    state.devInfo = await client.devInfo();
    applyPureSdModeDefaults(state.devInfo);
    updateConnectionUI();
    reportWebEpmTelemetry(state.devInfo);
    toast(`已连接设备: ${state.devInfo.model || state.devInfo.serial || 'ArkEPass'}`);
    await syncDeviceTime(false);
    await refreshDeviceOverview();
    if (state.activeTab === 'apps') {
      await scanInstalledAppsOnDevice();
    } else if (state.activeTab === 'operators') {
      await loadLocalOperators();
    } else if (state.activeTab === 'wifi') {
      await refreshWifiAndBambuStatus();
    } else if (state.activeTab === 'files') {
      await loadFileManagerDir(state.fmPath);
    }
    updateLivePreviewUI();
  } catch (err) {
    if (err && err.name === 'NotFoundError') return;
    toast(`连接失败: ${err.message || err}`);
    updateConnectionUI();
  }
}

async function disconnectDevice() {
  resetSnapshotView();
  await client.disconnect();
  state.devInfo = null;
  state.installedAppsFlash.clear();
  state.installedAppsSD.clear();
  state.deviceAppSlugs.clear();
  state.localOperators = [];
  updateConnectionUI();
  updateLivePreviewUI();
  renderAppsGrid();
  renderLocalOperators();
  toast('已断开 WebUSB EPM 设备');
}

// ---- Tab 2: Cloud App Store & Installed Apps ----

async function scanInstalledAppsOnDevice() {
  state.installedAppsFlash.clear();
  state.installedAppsSD.clear();
  state.deviceAppSlugs.clear();
  if (!client.connected) return;
  try {
    const flashList = await client.fileList('1:/apps');
    flashList.dirs.forEach((d) => {
      state.installedAppsFlash.add(d);
      state.deviceAppSlugs.add(d);
    });
  } catch { /* ignore */ }
  if (state.devInfo && state.devInfo.sdMounted) {
    try {
      const sdList = await client.fileList('0:/apps');
      sdList.dirs.forEach((d) => {
        state.installedAppsSD.add(d);
        state.deviceAppSlugs.add(d);
      });
    } catch { /* ignore */ }
  }
  try {
    const res = await client.execCommand('app list', 5000);
    for (const line of (res.stdout || '').split('\n')) {
      const m = line.match(/^\s*\[\d+\]\s+([A-Za-z0-9_-]+)/);
      if (m) state.deviceAppSlugs.add(m[1]);
    }
  } catch { /* ignore */ }
  renderAppsGrid();
}

async function loadCloudApps() {
  $('apps-count-badge').textContent = '加载中…';
  try {
    const data = await fetchStoreIndexJson('apps', 'store-apps');
    state.appsCatalog = Array.isArray(data.apps) ? data.apps : [];
    $('apps-count-badge').textContent = `${state.appsCatalog.length} 款云端应用`;
    renderAppsGrid();
  } catch (err) {
    $('apps-count-badge').textContent = '加载失败';
    $('apps-grid').innerHTML = `<div class="card-sub">拉取 store-apps/index.json 失败：${escapeHtml(err.message)}（可尝试切换右上角加速镜像）</div>`;
  }
}

function ensureAppPackSelection(app) {
  const packs = Array.isArray(app && app.data_packs) ? app.data_packs : [];
  if (!packs.length) return new Set();
  if (!state.appPackSel[app.slug]) {
    const s = new Set();
    for (const p of packs) {
      if (p.required || p.default_selected) s.add(p.id);
    }
    state.appPackSel[app.slug] = s;
  } else {
    for (const p of packs) {
      if (p.required) state.appPackSel[app.slug].add(p.id);
    }
  }
  return state.appPackSel[app.slug];
}

function getSelectedDataPacks(app) {
  const packs = Array.isArray(app && app.data_packs) ? app.data_packs : [];
  if (!packs.length) return [];
  const sel = ensureAppPackSelection(app);
  return packs.filter((p) => p.required || sel.has(p.id));
}

function sanitizePackRelPath(raw) {
  const s = String(raw || '').trim().replace(/\\/g, '/');
  if (!s || s.startsWith('/') || s.endsWith('/') || /^[a-zA-Z]:/.test(s) || s.includes('\0')) {
    throw new Error(`非法扩展包路径: ${raw}`);
  }
  const parts = s.split('/').filter((p) => p && p !== '.');
  if (!parts.length || parts.some((p) => p === '..')) {
    throw new Error(`扩展包路径包含禁止的穿越段: ${raw}`);
  }
  return parts.join('/');
}

async function fetchBytesWithProgress(url, expectedSize, onProgress) {
  const resp = await fetch(url);
  if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
  const total = Number(resp.headers.get('content-length') || expectedSize || 0);
  if (!resp.body || !resp.body.getReader) {
    const buf = new Uint8Array(await resp.arrayBuffer());
    if (onProgress) onProgress(buf.length, total || buf.length);
    return buf;
  }
  const reader = resp.body.getReader();
  const chunks = [];
  let loaded = 0;
  let lastReport = 0;
  while (true) {
    const { done, value } = await reader.read();
    if (done) break;
    if (value && value.length) {
      chunks.push(value);
      loaded += value.length;
      if (onProgress && (loaded - lastReport >= 256 * 1024 || (total > 0 && loaded >= total))) {
        lastReport = loaded;
        onProgress(loaded, total || loaded);
      }
    }
  }
  const out = new Uint8Array(loaded);
  let off = 0;
  for (const ch of chunks) {
    out.set(ch, off);
    off += ch.length;
  }
  if (onProgress) onProgress(loaded, total || loaded);
  return out;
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
    const installedHere = instSet.has(app.slug);
    const installedAny = installedHere || state.deviceAppSlugs.has(app.slug);
    const iconUrl = resolveStoreAssetUrl('store-apps', app.icon_path, app.icon_url);
    const packs = Array.isArray(app.data_packs) ? app.data_packs : [];
    const hasPacks = packs.length > 0;
    const isOpen = !!state.appPacksOpen[app.slug];
    const selSet = ensureAppPackSelection(app);
    const selPacks = packs.filter((p) => p.required || selSet.has(p.id));
    const selBytes = selPacks.reduce((acc, p) => acc + Number(p.size || 0), 0);
    const hasSDRecSel = selPacks.some((p) => p.recommended_storage === 'sd');

    let packsHtml = '';
    if (app.storage_hint) {
      packsHtml += `<div style="font-size:11.5px;color:#fcd34d;background:rgba(245,158,11,.10);border:1px solid rgba(245,158,11,.32);border-radius:7px;padding:6px 8px;line-height:1.45">${escapeHtml(app.storage_hint)}</div>`;
    }
    if (hasPacks) {
      const sdWarn = (hasSDRecSel && !toSD)
        ? `<div style="font-size:11.5px;color:#fef3c7;background:rgba(245,158,11,.14);border:1px solid rgba(245,158,11,.48);border-radius:7px;padding:6px 8px;display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap">
             <span>已选推荐 SD 卡存放的扩展包，板载 Flash 空间有限，建议改用 TF 卡 (0:/)</span>
             <button type="button" class="sm" data-app-switch-sd="1">切换目标到 TF 卡 (推荐)</button>
           </div>`
        : '';
      packsHtml += `
        <div class="row spread" style="gap:6px;flex-wrap:wrap">
          <button type="button" class="sm" data-app-packs-toggle="${escapeHtml(app.slug)}">
            选装扩展包 (已选 ${selPacks.length}/${packs.length} · 约 ${fmtSize(selBytes)}) ${isOpen ? '▴' : '▾'}
          </button>
        </div>`;
      if (isOpen) {
        const rows = packs.map((p) => {
          const isReq = !!p.required;
          const checked = isReq || selSet.has(p.id);
          const badge = isReq
            ? '<span class="badge info">默认必装</span>'
            : (p.recommended_storage === 'sd'
                ? '<span class="badge warn">选装 · 推荐 SD 卡</span>'
                : '<span class="badge">选装</span>');
          return `
            <label style="display:flex;align-items:flex-start;gap:7px;padding:6px 8px;border-radius:7px;background:rgba(15,23,42,.7);border:1px solid rgba(148,163,184,.2);font-size:11.5px;cursor:${isReq ? 'default' : 'pointer'};opacity:${isReq ? '.88' : '1'}">
              <input type="checkbox" style="margin-top:2px" data-app-pack-chk="${escapeHtml(app.slug)}" data-pack-id="${escapeHtml(p.id)}" ${checked ? 'checked' : ''} ${isReq ? 'disabled' : ''}>
              <div style="min-width:0;flex:1">
                <div style="display:flex;align-items:center;gap:5px;flex-wrap:wrap;font-weight:600">
                  <span>${escapeHtml(p.name)}</span>${badge}
                  <span style="font-family:var(--mono);font-weight:400;opacity:.75">${fmtSize(p.size || 0)}</span>
                </div>
                ${p.desc ? `<div style="font-size:10.5px;opacity:.72;margin-top:2px;line-height:1.35">${escapeHtml(p.desc)}</div>` : ''}
              </div>
            </label>`;
        }).join('');
        packsHtml += `
          <div style="border-top:1px solid rgba(148,163,184,.2);padding-top:8px;display:flex;flex-direction:column;gap:6px">
            <div class="row spread" style="gap:6px;flex-wrap:wrap">
              <div class="row" style="gap:6px">
                <button type="button" class="sm" data-app-packs-opt="${escapeHtml(app.slug)}" data-sel="0">仅基础版</button>
                <button type="button" class="sm" data-app-packs-opt="${escapeHtml(app.slug)}" data-sel="1">全选扩展包</button>
              </div>
              <span class="card-sub" style="font-family:var(--mono)">预计推送 ${fmtSize(selBytes)}</span>
            </div>
            ${sdWarn}
            <div style="display:grid;grid-template-columns:repeat(auto-fill,minmax(240px,1fr));gap:6px;max-height:260px;overflow-y:auto">${rows}</div>
          </div>`;
      } else if (sdWarn) {
        packsHtml += sdWarn;
      }
    }

    const card = document.createElement('div');
    card.className = 'app-card';
    if (hasPacks && isOpen) card.style.gridColumn = '1 / -1';
    card.innerHTML = `
      <div class="app-top">
        ${iconUrl ? `<img class="app-icon" src="${escapeHtml(iconUrl)}" alt="" loading="lazy">` : '<div class="app-icon"></div>'}
        <div class="app-meta">
          <div class="app-name">
            <span>${escapeHtml(app.name || app.slug)}</span>
            <span class="badge">${escapeHtml(app.version || '')}</span>
            ${installedHere ? '<span class="badge ok">已安装</span>' : (installedAny ? '<span class="badge info">另一盘已装</span>' : '')}
          </div>
          <div class="app-desc">${escapeHtml(app.desc || '')}</div>
        </div>
      </div>
      ${packsHtml}
      <div class="row spread" style="margin-top:auto">
        <span class="card-sub" style="font-family:var(--mono)">${escapeHtml(app.slug)} · ${fmtSize(app.size)}</span>
        <div class="row">
          ${installedAny && client.connected ? `<button type="button" class="sm success" data-app-run="${escapeHtml(app.slug)}">启动</button>` : ''}
          <button type="button" class="sm primary" data-app-install="${escapeHtml(app.slug)}">${installedHere ? '重装' : '安装'}</button>
          ${installedHere ? `<button type="button" class="sm danger" data-app-uninstall="${escapeHtml(app.slug)}">卸载</button>` : ''}
        </div>
      </div>
    `;
    grid.appendChild(card);
  }
}

async function installCloudApp(slug) {
  if (!client.connected) {
    toast('请先连接 WebUSB EPM 设备');
    return;
  }
  const app = state.appsCatalog.find((a) => a.slug === slug);
  if (!app) return;

  const selectedPacks = getSelectedDataPacks(app);
  const toSD = state.appsTarget === 'sd';
  const sdRecPacks = selectedPacks.filter((p) => p.recommended_storage === 'sd');
  if (sdRecPacks.length > 0 && !toSD) {
    const sdBytes = sdRecPacks.reduce((acc, p) => acc + Number(p.size || 0), 0);
    const ok = confirm(
      `检测到您勾选了 ${sdRecPacks.length} 个推荐 SD 卡存放的扩展包（共约 ${fmtSize(sdBytes)}），板载 Flash 空间有限，强烈建议切换至 TF 卡 (0:/) 安装。\n\n点击「确定」继续安装到板载 Flash，点击「取消」返回切换目标到 TF 卡。`
    );
    if (!ok) return;
  }

  const baseRel = toSD ? `sd/apps/${slug}` : `apps/${slug}`;
  try {
    setProgress('apps', true, 3, `正在下载 ${app.name} 元数据与程序包…`);
    const manResp = await fetch(resolveStoreAssetUrl('store-apps', app.manifest_path));
    if (!manResp.ok) throw new Error(`下载 manifest.json 失败 (HTTP ${manResp.status})`);
    const manBytes = new Uint8Array(await manResp.arrayBuffer());

    let iconBytes = null;
    if (app.icon_url || app.icon_path) {
      const iResp = await fetch(resolveStoreAssetUrl('store-apps', app.icon_path, app.icon_url));
      if (iResp.ok) iconBytes = new Uint8Array(await iResp.arrayBuffer());
    }

    const epappURL = resolveStoreAssetUrl('store-apps', app.epapp_path, app.download_url);
    setProgress('apps', true, 8, `正在下载 ${app.slug}/app.epapp (${fmtSize(app.size)})…`);
    const binResp = await fetch(epappURL);
    if (!binResp.ok) throw new Error(`下载 app.epapp 失败 (HTTP ${binResp.status})`);
    const binBytes = new Uint8Array(await binResp.arrayBuffer());

    if (app.sha256) {
      setProgress('apps', true, 12, '正在校验 app.epapp SHA-256…');
      const gotSha = await sha256Hex(binBytes);
      if (gotSha && gotSha.toLowerCase() !== String(app.sha256).toLowerCase()) {
        throw new Error(`SHA-256 校验失败: got ${gotSha.slice(0, 12)}, want ${app.sha256.slice(0, 12)}`);
      }
    }

    const appPushEnd = selectedPacks.length > 0 ? 18 : 94;
    setProgress('apps', true, 14, `正在创建设备目录 ${baseRel}…`);
    await client.fileMkdir(baseRel, true);
    await client.filePut(`${baseRel}/manifest.json`, manBytes);
    if (iconBytes) await client.filePut(`${baseRel}/icon.png`, iconBytes);
    await client.filePut(`${baseRel}/app.epapp`, binBytes, (done, total) => {
      const pct = 14 + (total > 0 ? Math.round((done / total) * (appPushEnd - 14)) : (appPushEnd - 14));
      setProgress('apps', true, pct, `正在推送 ${app.name} (${fmtSize(done)} / ${fmtSize(total)})…`);
    });

    if (selectedPacks.length > 0) {
      const madeDirs = new Set([baseRel]);
      const span = 76 / selectedPacks.length;
      for (let pi = 0; pi < selectedPacks.length; pi++) {
        const pack = selectedPacks[pi];
        const cleanRel = sanitizePackRelPath(pack.rel_path);
        const stepStart = 18 + Math.round(pi * span);
        const dlUrl = applyMirror(pack.download_url);
        setProgress('apps', true, stepStart, `正在下载扩展包 (${pi + 1}/${selectedPacks.length}): ${pack.name}…`);
        const packBytes = await fetchBytesWithProgress(dlUrl, pack.size, (done, total) => {
          const pct = stepStart + Math.round((total > 0 ? done / total : 1) * (span * 0.45));
          setProgress('apps', true, pct, `下载 (${pi + 1}/${selectedPacks.length}) ${pack.name}: ${fmtSize(done)} / ${fmtSize(total)}`);
        });
        if (pack.sha256) {
          const shaPct = stepStart + Math.round(span * 0.48);
          setProgress('apps', true, shaPct, `正在校验扩展包 SHA-256: ${pack.name}…`);
          const gotSha = await sha256Hex(packBytes);
          if (gotSha && gotSha.toLowerCase() !== String(pack.sha256).toLowerCase()) {
            throw new Error(`扩展包 ${pack.name} SHA-256 校验失败: got ${gotSha.slice(0, 12)}, want ${pack.sha256.slice(0, 12)}`);
          }
        }
        const remotePath = `${baseRel}/${cleanRel}`;
        const slashIdx = remotePath.lastIndexOf('/');
        const parentDir = slashIdx > 0 ? remotePath.slice(0, slashIdx) : baseRel;
        if (!madeDirs.has(parentDir)) {
          await client.fileMkdir(parentDir, true);
          madeDirs.add(parentDir);
        }
        const pushStart = stepStart + Math.round(span * 0.5);
        await client.filePut(remotePath, packBytes, (done, total) => {
          const pct = pushStart + Math.round((total > 0 ? done / total : 1) * (span * 0.5));
          setProgress('apps', true, pct, `推送 (${pi + 1}/${selectedPacks.length}) ${pack.name}: ${fmtSize(done)} / ${fmtSize(total)}`);
        });
      }
    }

    setProgress('apps', true, 96, '正在触发设备重新扫描应用 (app reload)…');
    await client.execCommand('app reload', 8000).catch(() => {});
    setProgress('apps', true, 100, `安装完成: ${app.name}`);
    await scanInstalledAppsOnDevice();
    await refreshDeviceOverview();
    toast(`已安装 ${app.name}${selectedPacks.length ? `（含 ${selectedPacks.length} 个资源包）` : ''} 到 ${toSD ? 'TF 卡' : '板载 Flash'}`);
    setTimeout(() => setProgress('apps', false), 1400);
  } catch (err) {
    setProgress('apps', false);
    toast(`安装 ${app.name} 失败: ${err.message}`);
  }
}

async function uninstallCloudApp(slug) {
  if (!client.connected) return;
  const toSD = state.appsTarget === 'sd';
  if (!confirm(`确定从${toSD ? ' TF 卡' : '板载 Flash '}卸载应用「${slug}」吗？`)) return;
  const targetDisp = toSD ? `0:/apps/${slug}` : `1:/apps/${slug}`;
  try {
    setProgress('apps', true, 30, `正在递归移除 ${targetDisp}…`);
    await deletePathRecursive(targetDisp, true);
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

async function installDebugLocalEpapp() {
  if (!client.connected) {
    toast('请先连接 WebUSB EPM 设备');
    return;
  }
  const epappFile = $('dbg-epapp-file').files && $('dbg-epapp-file').files[0];
  const manFile = $('dbg-manifest-file').files && $('dbg-manifest-file').files[0];
  const iconFile = $('dbg-icon-file').files && $('dbg-icon-file').files[0];
  if (!epappFile || !manFile) {
    toast('请同时选择 app.epapp 与 manifest.json');
    return;
  }
  try {
    const manText = await manFile.text();
    const manObj = JSON.parse(manText);
    const slug = String(manObj.slug || '').trim();
    if (!slug || !/^[A-Za-z0-9_-]{1,19}$/.test(slug)) {
      throw new Error(`manifest.json 中的 slug 无效: ${slug}`);
    }
    const toSD = state.appsTarget === 'sd';
    const baseRel = toSD ? `sd/apps/${slug}` : `apps/${slug}`;
    setProgress('apps', true, 10, `调试安装 ${slug} -> ${baseRel}…`);
    await client.fileMkdir(baseRel, true);
    await client.filePut(`${baseRel}/manifest.json`, new TextEncoder().encode(manText));
    if (iconFile) {
      await client.filePut(`${baseRel}/icon.png`, new Uint8Array(await iconFile.arrayBuffer()));
    }
    const bin = new Uint8Array(await epappFile.arrayBuffer());
    await client.filePut(`${baseRel}/app.epapp`, bin, (done, total) => {
      setProgress('apps', true, 25 + Math.round((done / Math.max(1, total)) * 68), `上传 ${slug}/app.epapp (${fmtSize(done)}/${fmtSize(total)})…`);
    });
    await client.execCommand('app reload', 8000);
    setProgress('apps', true, 100, `调试安装完成: ${slug}`);
    await scanInstalledAppsOnDevice();
    toast(`本地调试应用「${slug}」已安装并热刷新`);
    setTimeout(() => setProgress('apps', false), 1400);
  } catch (err) {
    setProgress('apps', false);
    toast(`本地调试安装失败: ${err.message}`);
  }
}

// ---- Tab 3: On-Device Operators & Cloud Operators (with Auto CORS Mirror Fallback) ----

async function loadLocalOperators() {
  if (!client.connected) return;
  const items = [];
  try {
    const prtsRes = await client.execCommand('prts status', 5000);
    const line = (prtsRes.stdout || '').split('\n')[0] || 'prts status 无输出';
    $('prts-status-line').textContent = line;
  } catch (err) {
    $('prts-status-line').textContent = `读取 prts status 失败: ${err.message}`;
  }

  try {
    const fl = await client.fileList('1:/assets');
    fl.dirs.forEach((d) => items.push({ id: d, drive: '1:', path: `1:/assets/${d}`, storage: 'Flash' }));
  } catch { /* ignore */ }
  if (state.devInfo && state.devInfo.sdMounted) {
    try {
      const sd = await client.fileList('0:/assets');
      sd.dirs.forEach((d) => items.push({ id: d, drive: '0:', path: `0:/assets/${d}`, storage: 'TF 卡' }));
    } catch { /* ignore */ }
  }

  state.localOperators = items;
  $('local-ops-badge').textContent = `${items.length} 个已装目录`;
  renderLocalOperators();
}

function renderLocalOperators() {
  const box = $('local-ops-list');
  if (!client.connected) {
    box.innerHTML = '';
    return;
  }
  if (!state.localOperators.length) {
    box.innerHTML = '<div class="card-sub">设备 1:/assets/ 与 0:/assets/ 下暂无自定义干员目录（当前使用内置默认回退动画）。</div>';
    return;
  }
  box.innerHTML = '';
  state.localOperators.forEach((op, idx) => {
    const el = document.createElement('div');
    el.className = 'local-op-item';
    el.innerHTML = `
      <div style="min-width:0">
        <div style="font-family:var(--mono);font-size:12.5px;font-weight:600;overflow:hidden;text-overflow:ellipsis;white-space:nowrap">[${idx}] ${escapeHtml(op.id)}</div>
        <div class="card-sub">${escapeHtml(op.storage)} · ${escapeHtml(op.path)}</div>
      </div>
      <div class="row" style="flex-shrink:0">
        <button type="button" class="sm primary" data-local-op-play="${idx}">播放</button>
        <button type="button" class="sm danger" data-local-op-del="${escapeHtml(op.path)}">删除</button>
      </div>
    `;
    box.appendChild(el);
  });
}

async function loadCloudOperators() {
  $('ops-count-badge').textContent = '加载中…';
  try {
    const data = await fetchStoreIndexJson('operators', 'store-operators');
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
    const prevUrl = resolveStoreAssetUrl('store-operators', op.preview_path, op.preview_url);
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

async function fetchWithMirrorFallback(rawUrl, onTry = null) {
  const u = String(rawUrl || '').trim();
  const isGitHubUrl =
    u.startsWith('https://github.com/') ||
    u.startsWith('https://raw.githubusercontent.com/') ||
    u.startsWith('https://objects.githubusercontent.com/');

  const attempts = [];
  if (isGitHubUrl) {
    for (const fb of FALLBACK_MIRRORS) {
      const proxied = applyMirrorWithPrefix(u, fb);
      if (proxied !== u) attempts.push({ url: proxied, label: fb });
    }
    attempts.push({ url: u, label: '直连 GitHub' });
  } else {
    attempts.push({ url: u, label: '官方镜像' });
  }

  let lastErr = null;
  for (const item of attempts) {
    if (onTry) onTry(item.label);
    try {
      const resp = await fetch(item.url);
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      return await resp.arrayBuffer();
    } catch (err) {
      lastErr = err;
    }
  }
  throw lastErr || new Error('所有下载源均失败');
}

function cleanDirToken(raw) {
  return String(raw || '')
    .replace(/[^a-zA-Z0-9._-]/g, '_')
    .replace(/_+/g, '_')
    .replace(/^[._]+|[._]+$/g, '')
    .slice(0, 64);
}

export function sanitizeOperatorDirId(rawId, epconfigBytes = null) {
  const primary = cleanDirToken(rawId);
  if (primary && /[a-zA-Z0-9]/.test(primary)) {
    return primary;
  }
  if (epconfigBytes) {
    try {
      const txt =
        typeof epconfigBytes === 'string'
          ? epconfigBytes
          : new TextDecoder().decode(
              epconfigBytes instanceof Uint8Array ? epconfigBytes : new Uint8Array(epconfigBytes)
            );
      const cfg = JSON.parse(txt.replace(/^\uFEFF/, ''));
      const candidates = [cfg && cfg.uuid, cfg && cfg.id, cfg && cfg.operatorName];
      for (const c of candidates) {
        const tok = cleanDirToken(c);
        if (tok && /[a-zA-Z0-9]/.test(tok)) {
          return tok;
        }
      }
    } catch {
      // ignore malformed epconfig.json during fallback dir id extraction
    }
  }
  return `op_${Date.now().toString(36)}`;
}

// ---- Pure-JS MP4 Box Codec Inspector (Zero Dependencies, 64-bit Box Size Safe) ----

const MP4_CONTAINER_BOXES = new Set(['moov', 'trak', 'mdia', 'minf', 'stbl', 'edts', 'dinf']);
const MP4_VIDEO_FOURCCS = new Set(['avc1', 'avc3', 'hvc1', 'hev1', 'av01', 'vp09', 'vp08', 'mp4v', 'mjpg', 'jpeg']);
const MP4_FOURCC_TO_CODEC = {
  avc1: 'h264',
  avc3: 'h264',
  hvc1: 'hevc',
  hev1: 'hevc',
  av01: 'av1',
  vp09: 'vp9',
  vp08: 'vp8',
  mp4v: 'mpeg4',
  mjpg: 'mjpeg',
  jpeg: 'mjpeg',
};
const MP4_H264_HIGH10_PROFILES = new Set([110, 122, 244]);

function readAscii4(bytes, offset) {
  return String.fromCharCode(bytes[offset], bytes[offset + 1], bytes[offset + 2], bytes[offset + 3]);
}

function readUint64AsNumber(view, offset) {
  const hi = view.getUint32(offset, false);
  const lo = view.getUint32(offset + 4, false);
  return hi * 4294967296 + lo;
}

function iterMp4Boxes(bytes, view, start, end, onBox) {
  let pos = start;
  while (pos + 8 <= end) {
    let size = view.getUint32(pos, false);
    const type = readAscii4(bytes, pos + 4);
    let hdr = 8;
    if (size === 1) {
      if (pos + 16 > end) break;
      size = readUint64AsNumber(view, pos + 8);
      hdr = 16;
    } else if (size === 0) {
      size = end - pos;
    }
    if (!Number.isFinite(size) || size < hdr || pos + size > end) break;
    const stop = onBox(type, pos + hdr, pos + size);
    if (stop) return true;
    pos += size;
  }
  return false;
}

function parseStsdVideoEntry(bytes, view, start, end) {
  if (start + 8 > end) return null;
  const entryCount = view.getUint32(start + 4, false);
  let pos = start + 8;
  const maxEntries = Math.min(entryCount, 32);
  for (let i = 0; i < maxEntries; i++) {
    if (pos + 8 > end) break;
    let esize = view.getUint32(pos, false);
    const fccRaw = readAscii4(bytes, pos + 4);
    let ehdr = 8;
    if (esize === 1) {
      if (pos + 16 > end) break;
      esize = readUint64AsNumber(view, pos + 8);
      ehdr = 16;
    } else if (esize === 0) {
      esize = end - pos;
    }
    if (!Number.isFinite(esize) || esize < ehdr || pos + esize > end) break;
    const fcc = fccRaw.toLowerCase();
    if (MP4_VIDEO_FOURCCS.has(fcc)) {
      const entryEnd = pos + esize;
      const width = pos + 36 <= entryEnd ? view.getUint16(pos + 32, false) : 0;
      const height = pos + 36 <= entryEnd ? view.getUint16(pos + 34, false) : 0;
      let profileIdc = 0;
      let is10Bit = false;
      if ((fcc === 'avc1' || fcc === 'avc3') && pos + 86 <= entryEnd) {
        iterMp4Boxes(bytes, view, pos + 86, entryEnd, (subType, subS, subE) => {
          if (subType === 'avcC' && subS + 2 <= subE) {
            profileIdc = bytes[subS + 1];
            if (MP4_H264_HIGH10_PROFILES.has(profileIdc)) {
              is10Bit = true;
            }
            return true;
          }
          return false;
        });
      }
      const codec = MP4_FOURCC_TO_CODEC[fcc] || fcc;
      if (fcc === 'avc1' || fcc === 'avc3') {
        if (is10Bit) {
          return {
            codec,
            fourcc: fcc,
            width,
            height,
            profileIdc,
            compatible: false,
            reason: `H.264 10-bit (profile_idc=${profileIdc}) 不被 F1C200s 硬件支持`,
          };
        }
        return {
          codec,
          fourcc: fcc,
          width,
          height,
          profileIdc,
          compatible: true,
          reason: 'H.264 8-bit 原生兼容',
        };
      }
      return {
        codec,
        fourcc: fcc,
        width,
        height,
        profileIdc: 0,
        compatible: false,
        reason: `不支持的视频编码 ${codec.toUpperCase()} (${fcc})`,
      };
    }
    pos += esize;
  }
  return null;
}

export function inspectOperatorMp4Bytes(input) {
  const bytes = input instanceof Uint8Array
    ? input
    : (input instanceof ArrayBuffer ? new Uint8Array(input) : new Uint8Array(0));
  if (bytes.length < 16) {
    return { codec: 'unknown', fourcc: '', width: 0, height: 0, profileIdc: 0, compatible: false, reason: 'MP4 数据过短' };
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  let found = null;

  const walk = (start, end) => {
    return iterMp4Boxes(bytes, view, start, end, (type, payloadS, payloadE) => {
      if (type === 'stsd') {
        const res = parseStsdVideoEntry(bytes, view, payloadS, payloadE);
        if (res) {
          found = res;
          return true;
        }
      } else if (MP4_CONTAINER_BOXES.has(type)) {
        if (walk(payloadS, payloadE)) return true;
      }
      return false;
    });
  };

  walk(0, bytes.length);
  if (found) return found;

  // Fallback scan around stsd marker for non-standard MP4 wrappers
  for (let i = 4; i + 8 <= bytes.length; i++) {
    if (bytes[i] === 0x73 && bytes[i + 1] === 0x74 && bytes[i + 2] === 0x73 && bytes[i + 3] === 0x64) {
      const scanEnd = Math.min(bytes.length, i + 512);
      for (let j = i + 8; j + 4 <= scanEnd; j++) {
        const fcc = readAscii4(bytes, j).toLowerCase();
        if (MP4_VIDEO_FOURCCS.has(fcc)) {
          const codec = MP4_FOURCC_TO_CODEC[fcc] || fcc;
          const compatible = fcc === 'avc1' || fcc === 'avc3';
          return {
            codec,
            fourcc: fcc,
            width: 0,
            height: 0,
            profileIdc: 0,
            compatible,
            reason: compatible ? 'H.264 8-bit 原生兼容' : `不支持的视频编码 ${codec.toUpperCase()} (${fcc})`,
          };
        }
      }
    }
  }

  return { codec: 'unknown', fourcc: '', width: 0, height: 0, profileIdc: 0, compatible: true, reason: '未检测到不兼容视频流' };
}

// ---- Centered Operator Transfer Modal Controller ----

function setOpModalStage(stageText, pct) {
  const clamped = Math.max(0, Math.min(100, Math.round(Number(pct) || 0)));
  if ($('op-modal-stage')) $('op-modal-stage').textContent = stageText;
  if ($('op-modal-pct')) $('op-modal-pct').textContent = `${clamped}%`;
  if ($('op-modal-bar')) $('op-modal-bar').style.width = `${clamped}%`;
}

function appendOpModalLog(line) {
  const el = $('op-modal-log');
  if (!el || !line) return;
  const ts = new Date().toLocaleTimeString();
  el.textContent += `${el.textContent ? '\n' : ''}[${ts}] ${line}`;
  el.scrollTop = el.scrollHeight;
}

function setOpModalCodecBadge(text, cls = 'info') {
  const el = $('op-modal-codec');
  if (!el) return;
  el.textContent = text;
  el.className = `badge ${cls}`.trim();
}

function openOpTransferModal({ name, id, targetLabel, thumbUrl = '' }) {
  state.opModal.open = true;
  state.opModal.running = true;
  state.opModal.pendingDecision = null;

  if ($('op-modal-name')) $('op-modal-name').textContent = name || id || '干员素材';
  if ($('op-modal-id')) $('op-modal-id').textContent = id || 'local.zip';
  if ($('op-modal-target')) $('op-modal-target').textContent = targetLabel || 'Flash 1:/assets/';

  const img = $('op-modal-thumb');
  const ph = $('op-modal-thumb-ph');
  if (img && ph) {
    if (thumbUrl) {
      img.src = thumbUrl;
      img.style.display = 'block';
      ph.style.display = 'none';
      img.onerror = () => {
        img.style.display = 'none';
        ph.style.display = 'flex';
      };
    } else {
      img.style.display = 'none';
      ph.style.display = 'flex';
    }
  }

  setOpModalCodecBadge('待体检', 'info');
  setOpModalStage('1/4 拉取与校验', 0);
  if ($('op-modal-codec-warn')) $('op-modal-codec-warn').style.display = 'none';
  if ($('op-modal-log')) $('op-modal-log').textContent = '';
  if ($('op-modal-result')) {
    $('op-modal-result').style.display = 'none';
    $('op-modal-result').className = 'op-modal-result';
    $('op-modal-result').textContent = '';
  }
  if ($('op-modal-manual-dl')) $('op-modal-manual-dl').style.display = 'none';

  const closeBtn = $('btn-op-modal-close');
  if (closeBtn) {
    closeBtn.disabled = true;
    closeBtn.textContent = '推送中…';
    closeBtn.className = 'sm primary';
  }
  if ($('op-transfer-modal')) $('op-transfer-modal').classList.add('open');
}

function askOpModalCodecWarning(detailMessage) {
  return new Promise((resolve) => {
    const box = $('op-modal-codec-warn');
    const txt = $('op-modal-codec-warn-txt');
    if (txt) txt.textContent = detailMessage;
    if (box) box.style.display = 'flex';
    state.opModal.pendingDecision = (forcePush) => {
      if (box) box.style.display = 'none';
      state.opModal.pendingDecision = null;
      resolve(Boolean(forcePush));
    };
  });
}

function finishOpTransferModal(summaryText) {
  state.opModal.running = false;
  setOpModalStage('4/4 热刷新完成', 100);
  const resEl = $('op-modal-result');
  if (resEl) {
    resEl.className = 'op-modal-result ok';
    resEl.textContent = `导入完成：${summaryText}`;
    resEl.style.display = 'block';
  }
  const closeBtn = $('btn-op-modal-close');
  if (closeBtn) {
    closeBtn.disabled = false;
    closeBtn.textContent = '完成';
    closeBtn.className = 'sm primary';
  }
}

function failOpTransferModal(errorText, { manualUrl = '', cancelled = false } = {}) {
  state.opModal.running = false;
  const resEl = $('op-modal-result');
  if (resEl) {
    resEl.className = cancelled ? 'op-modal-result' : 'op-modal-result err';
    resEl.textContent = cancelled ? `已取消导入：${errorText}` : `导入失败：${errorText}`;
    resEl.style.display = 'block';
  }
  const manualLink = $('op-modal-manual-dl');
  if (manualLink) {
    if (manualUrl) {
      manualLink.href = manualUrl;
      manualLink.style.display = 'inline-flex';
    } else {
      manualLink.style.display = 'none';
    }
  }
  const closeBtn = $('btn-op-modal-close');
  if (closeBtn) {
    closeBtn.disabled = false;
    closeBtn.textContent = '关闭';
    closeBtn.className = 'sm';
  }
}

function closeOpTransferModal() {
  if (state.opModal.running) return;
  state.opModal.open = false;
  if ($('op-transfer-modal')) $('op-transfer-modal').classList.remove('open');
}

async function pushOperatorZipBuffer(opId, arrayBuffer, label, meta = {}) {
  if (!client.connected) {
    toast('请先连接 WebUSB EPM 设备');
    return;
  }
  const toSD = state.opsTarget === 'sd';
  const targetPrefix = toSD ? 'TF 0:/assets/' : 'Flash 1:/assets/';
  if (!meta.modalOpened) {
    openOpTransferModal({
      name: label,
      id: opId || 'local.zip',
      targetLabel: targetPrefix,
      thumbUrl: meta.thumbUrl || '',
    });
    setOpModalStage('1/4 拉取与校验', 20);
    appendOpModalLog(`已读取本地压缩包 ${label} (${fmtSize(arrayBuffer.byteLength)})`);
  }

  let lastPct = 25;
  try {
    setOpModalStage('2/4 编码体检与解包', 28);
    appendOpModalLog(`正在解包并校验 epconfig.json…`);
    const { files, suggestedId } = await parseOperatorZip(arrayBuffer);
    const epconfigEntry = files.find((f) => f.rel.toLowerCase() === 'epconfig.json');
    const cleanId = sanitizeOperatorDirId(opId || suggestedId, epconfigEntry ? epconfigEntry.data : null);
    const baseRel = toSD ? `sd/assets/${cleanId}` : `assets/${cleanId}`;
    if ($('op-modal-target')) $('op-modal-target').textContent = `${targetPrefix}${cleanId}`;

    // Pure-JS MP4 codec check on every .mp4 inside the ZIP
    const mp4Files = files.filter((f) => /\.mp4$/i.test(f.rel));
    const badVideos = [];
    for (const vf of mp4Files) {
      const info = inspectOperatorMp4Bytes(vf.data);
      if (!info.compatible) {
        badVideos.push({ rel: vf.rel, info });
      }
    }

    if (badVideos.length > 0) {
      const badSummary = badVideos.map((b) => `${b.rel} (${(b.info.codec || b.info.fourcc || 'unknown').toUpperCase()})`).join('、');
      setOpModalCodecBadge(`不兼容 · ${badVideos[0].info.codec.toUpperCase()}`, 'danger');
      setOpModalStage('2/4 编码体检异常（等待确认）', 36);
      appendOpModalLog(`编码体检警告：${badSummary}`);
      const warnMsg = `检测到该素材包含 F1C200s 硬件不支持的编码（如 HEVC/H.265），直接推送会在设备端提示“干员素材有问题”。建议切换至官方国内镜像（B 机自动预转码）或使用桌面端 ArkEPass Studio 自动转码推送。\n不兼容文件：${badSummary}`;
      const forceContinue = await askOpModalCodecWarning(warnMsg);
      if (!forceContinue) {
        appendOpModalLog('用户已取消不兼容编码干员导入。');
        failOpTransferModal('素材包含 F1C200s 不支持的视频编码，已中止写入设备。', { cancelled: true });
        return;
      }
      appendOpModalLog('用户选择强制继续推送不兼容视频素材…');
    } else if (mp4Files.length > 0) {
      setOpModalCodecBadge('H.264 8-bit 兼容', 'ok');
      appendOpModalLog(`编码体检通过：共 ${mp4Files.length} 个 MP4 均为 F1C200s 兼容 H.264 8-bit`);
    } else {
      setOpModalCodecBadge('无 MP4 跳过', 'info');
      appendOpModalLog('素材包不含 MP4 视频，跳过视频编码检查');
    }

    const totalBytes = files.reduce((acc, f) => acc + f.data.length, 0);
    let sentBytes = 0;

    lastPct = 40;
    setOpModalStage('3/4 推送到通行证', 40);
    appendOpModalLog(`创建设备目录 ${baseRel}（共 ${files.length} 个文件，${fmtSize(totalBytes)}）…`);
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
      lastPct = 42 + (totalBytes > 0 ? Math.round((fileStart / totalBytes) * 52) : 0);
      setOpModalStage(`3/4 推送到通行证 (${i + 1}/${files.length})`, lastPct);
      appendOpModalLog(`写入 ${f.rel} (${fmtSize(f.data.length)})…`);
      await client.filePut(fullRel, f.data, (done) => {
        const cur = fileStart + done;
        const pct = 42 + (totalBytes > 0 ? Math.round((cur / totalBytes) * 52) : 52);
        lastPct = pct;
        setOpModalStage(`3/4 推送到通行证 (${i + 1}/${files.length}) · ${fmtSize(cur)}/${fmtSize(totalBytes)}`, pct);
      });
      sentBytes += f.data.length;
    }

    lastPct = 96;
    setOpModalStage('4/4 热刷新完成', 96);
    appendOpModalLog('文件写入完成，正在执行 prts reload 热刷新干员目录…');
    await client.execCommand('prts reload', 12000).catch(() => {});
    await Promise.allSettled([loadLocalOperators(), refreshDeviceOverview()]);
    const destDesc = `${targetPrefix}${cleanId}`;
    appendOpModalLog(`全部完成！已写入 ${destDesc}`);
    finishOpTransferModal(`干员「${label}」已写入 ${destDesc} 并热刷新生效`);
    toast(`干员「${label}」推送成功并已热刷新！`);
  } catch (err) {
    appendOpModalLog(`失败：${err.message}`);
    appendCli(`[干员推送失败] ${label}: ${err.message}`);
    setOpModalStage('推送失败', lastPct);
    failOpTransferModal(err.message);
    toast(`推送干员失败: ${err.message}`, 6000);
  }
}

async function pushCloudOperator(opId) {
  if (!client.connected) {
    toast('请先连接 WebUSB EPM 设备');
    return;
  }
  const op = state.opsCatalog.find((o) => o.id === opId);
  if (!op) return;

  const rawUrl = resolveStoreAssetUrl('store-operators', op.pack_path, op.download_url);
  if (!rawUrl) {
    toast('该干员缺少压缩包地址');
    return;
  }
  const prevUrl = resolveStoreAssetUrl('store-operators', op.preview_path, op.preview_url);
  const toSD = state.opsTarget === 'sd';
  openOpTransferModal({
    name: op.name,
    id: op.id,
    targetLabel: toSD ? 'TF 0:/assets/' : 'Flash 1:/assets/',
    thumbUrl: prevUrl,
  });

  try {
    setOpModalStage('1/4 拉取与校验', 6);
    const ab = await fetchWithMirrorFallback(rawUrl, (srcLabel) => {
      setOpModalStage('1/4 拉取与校验', 12);
      appendOpModalLog(`尝试拉取 ${op.name}（通道：${srcLabel}，约 ${fmtSize(op.size)}）…`);
    });
    setOpModalStage('1/4 拉取与校验', 20);
    appendOpModalLog(`已下载 ${fmtSize(ab.byteLength)}`);
    if (op.sha256) {
      appendOpModalLog('正在校验 SHA-256 完整性…');
      const got = await sha256Hex(new Uint8Array(ab));
      if (got && got.toLowerCase() !== String(op.sha256).toLowerCase()) {
        throw new Error('下载包 SHA-256 校验失败');
      }
      appendOpModalLog('SHA-256 校验通过');
    }
    setOpModalStage('1/4 拉取与校验', 25);
    await pushOperatorZipBuffer(op.id, ab, op.name, { modalOpened: true, thumbUrl: prevUrl });
  } catch (err) {
    const dlUrl = applyMirror(rawUrl);
    appendOpModalLog(`自动拉取失败：${err.message}`);
    failOpTransferModal(
      `自动尝试直连与镜像均未能拉取「${op.name}」（${err.message}）。可点击下方按钮由浏览器手动下载 .zip 后拖入本地导入框。`,
      { manualUrl: dlUrl }
    );
  }
}

// ---- Tab 4: Wi-Fi Provisioning & Bambu Status ----

async function refreshWifiAndBambuStatus() {
  if (!client.connected) return;
  const outEl = $('wifi-status-out');
  outEl.textContent = '正在查询 wifi status / wifi cfg / net / bambu stat…';
  try {
    const [wSt, wCfg, netRes, bRes] = await Promise.all([
      client.execCommand('wifi status', 5000).catch((e) => ({ stdout: `[wifi status err] ${e.message}` })),
      client.execCommand('wifi cfg', 4000).catch(() => ({ stdout: '' })),
      client.execCommand('net', 4000).catch(() => ({ stdout: '' })),
      client.execCommand('bambu stat', 4000).catch(() => ({ stdout: '' })),
    ]);
    const blocks = [
      '=== wifi status ===\n' + (wSt.stdout || '(无输出)').trim(),
      '=== wifi cfg ===\n' + (wCfg.stdout || '(无输出)').trim(),
      '=== net ===\n' + (netRes.stdout || '(无输出)').trim(),
      '=== bambu stat ===\n' + (bRes.stdout || '(无输出)').trim(),
    ];
    outEl.textContent = blocks.join('\n\n');
  } catch (err) {
    outEl.textContent = `查询失败: ${err.message}`;
  }
}

async function scanWifiAPs() {
  if (!client.connected) return;
  const box = $('wifi-ap-list');
  box.innerHTML = '<div class="card-sub">正在扫描附近 2.4 GHz Wi-Fi（约需 3~5 秒）…</div>';
  try {
    const res = await client.execCommand('wifi scan', 12000);
    const aps = parseWifiScanText(res.stdout);
    if (!aps.length) {
      box.innerHTML = `<div class="card-sub">未扫描到热点：${escapeHtml((res.stdout || '').trim())}</div>`;
      return;
    }
    box.innerHTML = '';
    for (const ap of aps) {
      const div = document.createElement('div');
      div.className = 'wifi-ap';
      div.dataset.ssid = ap.hidden ? '' : ap.ssid;
      div.innerHTML = `
        <div>
          <strong>${escapeHtml(ap.ssid)}</strong>
          <div class="card-sub" style="font-family:var(--mono)">CH ${ap.channel} · ${escapeHtml(ap.security)} · ${escapeHtml(ap.bssid)}</div>
        </div>
        <span class="badge ${ap.rssi >= -65 ? 'ok' : (ap.rssi >= -80 ? 'warn' : 'danger')}">${ap.rssi} dBm</span>
      `;
      div.addEventListener('click', () => {
        if (!ap.hidden) {
          $('wifi-ssid').value = ap.ssid;
          $('wifi-pass').focus();
          toast(`已选中热点: ${ap.ssid}`);
        }
      });
      box.appendChild(div);
    }
  } catch (err) {
    box.innerHTML = `<div class="card-sub">扫描失败：${escapeHtml(err.message)}</div>`;
  }
}

// ---- Tab 4.5: Dual Web Theme, Intro Overlay & 6 Official Theme Packs ----

let splashTimer = null;

function applyWebTheme(theme) {
  const t = theme === 'prts' ? 'prts' : 'rhine';
  state.webTheme = t;
  if (typeof document !== 'undefined') {
    document.documentElement.setAttribute('data-theme', t);
  }
  if (typeof localStorage !== 'undefined') {
    localStorage.setItem('arkepass_web_theme', t);
  }
  const btn = $('btn-web-theme');
  if (btn) {
    btn.textContent = t === 'prts' ? '主题：PRTS 深色' : '主题：莱茵浅色';
  }
  if (state.subModal && state.subModal.open && state.subModal.mode === 'form') {
    void ensureSubmissionTurnstileRendered(true);
  }
}

function dismissBootIntro() {
  clearTimeout(splashTimer);
  const el = $('boot-splash');
  if (!el || el.classList.contains('gone')) return;
  el.classList.add('hidden');
  setTimeout(() => el.classList.add('gone'), 320);
}

function playBootIntro(force = false) {
  const el = $('boot-splash');
  if (!el) return;
  const skipPref = typeof localStorage !== 'undefined' && localStorage.getItem('arkepass_web_skip_intro') === '1';
  if (!force && skipPref) {
    el.classList.add('gone');
    return;
  }
  const chk = $('chk-splash-disable');
  if (chk) chk.checked = skipPref;

  const isPrts = state.webTheme === 'prts';
  el.classList.remove('gone', 'hidden', 'mode-rhine', 'mode-prts');
  el.classList.add(isPrts ? 'mode-prts' : 'mode-rhine');
  $('splash-rhine-view').style.display = isPrts ? 'none' : 'block';
  $('splash-prts-view').style.display = isPrts ? 'flex' : 'none';

  // Restart CSS animations cleanly on replay
  const fill = $('splash-rhine-fill');
  if (fill) {
    fill.style.animation = 'none';
    void fill.offsetWidth;
    fill.style.animation = '';
  }
  const diam = $('splash-prts-diamond');
  const wm = $('splash-prts-wordmark');
  if (diam && wm) {
    diam.style.animation = 'none';
    wm.style.animation = 'none';
    void diam.offsetWidth;
    diam.style.animation = '';
    wm.style.animation = '';
  }

  clearTimeout(splashTimer);
  splashTimer = setTimeout(() => dismissBootIntro(), 2050);
}

function getFelThemeChoices() {
  const catalog = getMergedThemesCatalog();
  const list = [];
  const seen = new Set();
  for (const t of catalog) {
    seen.add(t.id);
    list.push({
      id: t.id,
      index: t.index,
      name: t.name,
      accent: t.accent || '#23ADE5',
      sub: t.id === 'prts'
        ? '内置默认 · 免上传'
        : t.isOfficial
          ? `${t.index} · 外置包 · 刷机时自动下载`
          : `社区主题 · 刷机时自动下载`,
      isOfficial: t.isOfficial,
      isStore: t.isStore,
      isCustom: false,
      meta: t,
    });
  }
  for (const ct of state.felCustomThemes.values()) {
    if (seen.has(ct.id)) continue;
    list.push({
      id: ct.id,
      index: -1,
      name: ct.name || ct.id,
      accent: ct.accent || '#23ADE5',
      sub: `自定义 .zip · 已就绪 (${ct.files.length} 文件)`,
      isOfficial: false,
      isStore: false,
      isCustom: true,
      meta: ct,
    });
  }
  return list;
}

function renderFelThemePicker() {
  const grid = $('fel-theme-grid');
  if (!grid) return;
  const choices = getFelThemeChoices();
  if (!choices.some((c) => c.id === state.felThemeId)) {
    state.felThemeId = 'prts';
    state.felUITheme = 1;
  }
  grid.innerHTML = '';
  for (const t of choices) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = `fel-theme-opt${state.felThemeId === t.id ? ' active' : ''}`;
    btn.innerHTML = `
      <span class="fel-theme-dot" style="background:${t.accent}"></span>
      <div>
        <div class="fel-theme-name">${escapeHtml(t.name)}</div>
        <div class="fel-theme-sub">${escapeHtml(t.sub)}</div>
      </div>
    `;
    btn.addEventListener('click', () => {
      state.felThemeId = t.id;
      state.felUITheme = t.index >= 0 ? t.index : 0xff;
      renderFelThemePicker();
    });
    grid.appendChild(btn);
  }
}

async function stageCustomThemeZipForFel(file) {
  if (!file) return;
  try {
    const ab = await file.arrayBuffer();
    const files = await unpackThemeZipBuffer(ab);
    const tjEntry = files.find((f) => f.name === 'theme.json');
    let rawId = '';
    let displayName = '';
    let accent = '#23ADE5';
    if (tjEntry) {
      let doc;
      try {
        doc = JSON.parse(new TextDecoder().decode(tjEntry.bytes));
      } catch {
        throw new Error('theme.json 不是合法 JSON');
      }
      if (doc && typeof doc.id === 'string') rawId = doc.id;
      if (doc && typeof doc.name === 'string') displayName = doc.name;
      if (doc && typeof doc.accent === 'string' && doc.accent.trim()) accent = doc.accent.trim();
    }
    if (!rawId) {
      rawId = file.name.replace(/\.zip$/i, '');
    }
    const themeId = rawId
      .toLowerCase()
      .trim()
      .replace(/[^a-z0-9_-]+/g, '_')
      .replace(/^[_-]+|[_-]+$/g, '')
      .slice(0, 23);
    if (!isValidThemeID(themeId)) {
      throw new Error(`无法解析合法主题 ID（需 1..23 位 [a-z0-9_-]）: ${rawId}`);
    }
    // Validate TPK1 packability immediately
    buildThemePackTPK1(themeId, files);
    state.felCustomThemes.set(themeId, {
      id: themeId,
      name: displayName || themeId,
      accent,
      files,
    });
    state.felThemeId = themeId;
    state.felUITheme = 0xff;
    renderFelThemePicker();
    toast(`已暂存自定义 FEL 主题：${displayName || themeId} (${themeId})，开始线刷时将一并写入`);
  } catch (err) {
    toast(`导入自定义 FEL 主题失败: ${err.message}`);
  }
}

async function prepareFelThemePack(themeId, onLog) {
  const tid = String(themeId || 'prts').toLowerCase().trim();
  if (!tid || tid === 'prts') {
    return null;
  }
  const custom = state.felCustomThemes.get(tid);
  if (custom && Array.isArray(custom.files) && custom.files.length > 0) {
    const tpk = buildThemePackTPK1(tid, custom.files);
    if (onLog) onLog(`[主题包] 已封装自定义主题 TPK1: ${tid} (${custom.files.length} 文件, ${Math.ceil(tpk.length / 1024)} KiB)`);
    return tpk;
  }

  if (!state.themesStoreLoaded) {
    await loadCloudThemes(false).catch(() => {});
  }
  const catalog = getMergedThemesCatalog();
  const item = catalog.find((t) => t.id === tid);
  if (!item) {
    throw new Error(`未找到主题 "${tid}"（请确认云端主题库已同步或重新导入自定义 .zip）`);
  }

  let files = null;
  let storeErr = null;
  if (item.isStore || item.pack_path || item.download_url) {
    try {
      if (onLog) onLog(`[主题包] 正在从 store-themes 拉取 ${item.name} (${tid}/pack.zip)…`);
      const zipBytes = await fetchBranchAssetWithMirrors('store-themes', item.pack_path || `themes/${tid}/pack.zip`, item.download_url || '');
      if (item.pack_sha256) {
        const gotSha = await sha256Hex(zipBytes);
        if (gotSha && gotSha.toLowerCase() !== String(item.pack_sha256).toLowerCase()) {
          throw new Error(`SHA-256 校验失败: got ${gotSha.slice(0, 12)}, want ${item.pack_sha256.slice(0, 12)}`);
        }
      }
      files = await unpackThemeZipBuffer(zipBytes.buffer.slice(zipBytes.byteOffset, zipBytes.byteOffset + zipBytes.byteLength));
    } catch (err) {
      storeErr = err;
      if (!item.isOfficial) {
        throw new Error(`拉取云端主题 ${tid} 失败: ${err.message}`);
      }
    }
  }

  if (!files) {
    if (!item.isOfficial) {
      throw new Error(`无法获取主题包 ${tid}${storeErr ? `: ${storeErr.message}` : ''}`);
    }
    if (onLog) onLog(`[主题包] store-themes 不可用，回退至 main 分支拉取官方主题 ${tid}…`);
    files = [];
    for (const fname of THEME_PACK_FILES) {
      const bytes = await fetchRepoAssetWithMirrors(`assets/theme_packs/${tid}/${fname}`);
      files.push({ name: fname, bytes });
    }
  }

  const tpk = buildThemePackTPK1(tid, files);
  if (onLog) onLog(`[主题包] 已封装 TPK1 主题包 ${tid} (${files.length} 文件, ${Math.ceil(tpk.length / 1024)} KiB)，将随 FEL 写入 1:/themes/${tid}/`);
  return tpk;
}

function getMergedThemesCatalog() {
  const byId = new Map();
  const list = [];
  for (const t of OFFICIAL_THEMES) {
    const entry = {
      id: t.id,
      index: t.index,
      name: t.name,
      sub: t.sub,
      accent: t.accent,
      bg: t.bg,
      dark: t.dark,
      egg: t.egg,
      isOfficial: true,
      isStore: false,
      author: '',
      version: '',
      description: '',
      pack_path: '',
      pack_size: 0,
      pack_sha256: '',
      download_url: '',
      preview_path: '',
    };
    byId.set(t.id, entry);
    list.push(entry);
  }
  for (const st of state.themesCatalog) {
    const tid = String(st && st.id ? st.id : '').toLowerCase().trim();
    if (!tid) continue;
    const existing = byId.get(tid);
    if (existing) {
      existing.isStore = true;
      if (st.author) existing.author = st.author;
      if (st.version) existing.version = st.version;
      if (st.description) existing.description = st.description;
      if (st.pack_path) existing.pack_path = st.pack_path;
      if (st.pack_size) existing.pack_size = Number(st.pack_size) || 0;
      if (st.pack_sha256) existing.pack_sha256 = st.pack_sha256;
      if (st.download_url) existing.download_url = st.download_url;
      if (st.preview_path) existing.preview_path = st.preview_path;
    } else {
      const dark = st.is_dark !== false;
      const item = {
        id: tid,
        index: -1,
        name: st.name || tid,
        sub: st.author ? `社区主题 · ${st.author}` : '云端社区主题',
        accent: st.accent || '#23ADE5',
        bg: dark ? '#0D1320' : '#F3F5F8',
        dark,
        egg: st.easter_egg_name || '',
        isOfficial: false,
        isStore: true,
        author: st.author || '',
        version: st.version || '',
        description: st.description || '',
        pack_path: st.pack_path || `themes/${tid}/pack.zip`,
        pack_size: Number(st.pack_size) || 0,
        pack_sha256: st.pack_sha256 || '',
        download_url: st.download_url || '',
        preview_path: st.preview_path || '',
      };
      byId.set(tid, item);
      list.push(item);
    }
  }
  return list;
}

async function loadCloudThemes(showToast = false) {
  const sBadge = $('themes-store-badge');
  if (sBadge) sBadge.textContent = '同步中…';
  try {
    const data = await fetchStoreIndexJson('themes', 'store-themes');
    state.themesCatalog = Array.isArray(data.themes) ? data.themes : [];
    state.themesStoreLoaded = true;
    if (sBadge) sBadge.textContent = `store-themes (${state.themesCatalog.length} 套云端主题)`;
    renderThemesTab();
    renderFelThemePicker();
    if (showToast) toast(`云端主题库已同步（共 ${state.themesCatalog.length} 套主题）`);
  } catch (err) {
    state.themesStoreLoaded = false;
    if (sBadge) sBadge.textContent = '内置官方 6 套（云端回退）';
    renderThemesTab();
    renderFelThemePicker();
    if (showToast) toast(`拉取 store-themes/index.json 失败，已回退官方列表: ${err.message}`);
  }
}

function renderThemesTab() {
  const grid = $('themes-grid');
  if (!grid) return;
  const catalog = getMergedThemesCatalog();
  const badge = $('themes-device-badge');
  if (badge) {
    const cur = catalog.find((t) => (state.deviceThemeId ? t.id === state.deviceThemeId : t.index === state.deviceTheme));
    if (cur) {
      badge.textContent = `设备当前：${cur.name} (${cur.id})`;
    } else if (state.deviceThemeId) {
      badge.textContent = `设备当前：${state.deviceThemeId}`;
    } else {
      badge.textContent = client.connected ? '设备当前：未读取' : '未连接设备';
    }
  }
  grid.innerHTML = '';
  for (const t of catalog) {
    const isCur = state.deviceThemeId ? (state.deviceThemeId === t.id) : (t.index >= 0 && state.deviceTheme === t.index);
    const card = document.createElement('div');
    card.className = `theme-card${isCur ? ' active' : ''}`;
    const swText = t.id === 'prts' ? '默认' : (t.isOfficial ? `0${t.index}` : '云端');
    const metaParts = [t.sub];
    if (t.version) metaParts.push(`v${t.version}`);
    if (t.egg) metaParts.push(`彩蛋：${t.egg}`);
    if (t.pack_size) metaParts.push(fmtSize(t.pack_size));
    card.innerHTML = `
      <div class="theme-swatch-row">
        <span class="theme-swatch" style="background:${t.bg};color:${t.accent};border-color:${t.accent}">${escapeHtml(swText)}</span>
        <div>
          <div style="font-weight:700;font-size:13.5px">${escapeHtml(t.name)}</div>
          <div class="card-sub" style="font-family:var(--mono);font-size:11px">${escapeHtml(metaParts.join(' · '))}</div>
        </div>
      </div>
      ${t.description ? `<div class="card-sub" style="font-size:12px">${escapeHtml(t.description)}</div>` : ''}
      <div class="row">
        <button type="button" class="sm" data-theme-apply="${t.id}" ${client.connected ? '' : 'disabled'}>立即切换</button>
        <button type="button" class="sm primary" data-theme-push="${t.id}" ${client.connected ? '' : 'disabled'}>推送并应用</button>
      </div>
    `;
    grid.appendChild(card);
  }
}

async function queryDeviceTheme() {
  if (!client.connected) return;
  try {
    const res = await client.execCommand('ui theme', 4000);
    const stdout = String(res.stdout || '');
    const mId = stdout.match(/UI\s+theme\s*[:->]+\s*(\d+)\s*\(\s*([a-z0-9_-]+)/i);
    if (mId) {
      state.deviceTheme = Number(mId[1]);
      state.deviceThemeId = mId[2].toLowerCase();
      renderThemesTab();
      return;
    }
    const m = stdout.match(/UI\s+theme\s*[:->]+\s*(\d+)/i);
    if (m) {
      state.deviceTheme = Number(m[1]);
      const meta = OFFICIAL_THEMES.find((t) => t.index === state.deviceTheme);
      state.deviceThemeId = meta ? meta.id : '';
      renderThemesTab();
    }
  } catch (_) {}
}

async function applyDeviceTheme(themeIdOrIdx) {
  if (!client.connected) return;
  const raw = String(themeIdOrIdx || '').trim().toLowerCase();
  const meta = OFFICIAL_THEMES.find((t) => t.id === raw || String(t.index) === raw);
  const tid = meta ? meta.id : raw;
  if (!tid) return;
  try {
    await client.execCommand(`ui theme ${tid}`, 5000);
    state.deviceThemeId = tid;
    if (meta) state.deviceTheme = meta.index;
    renderThemesTab();
    toast(`已切换设备主题：${meta ? meta.name : tid}`);
  } catch (err) {
    toast(`切换主题失败: ${err.message}`);
  }
}

async function importCustomThemeZip(file) {
  if (!file || !client.connected) return;
  try {
    setProgress('themes', true, 5, `正在解析自定义主题压缩包 ${file.name}…`);
    const ab = await file.arrayBuffer();
    const rawEntries = await extractZipRawEntries(ab);
    if (!rawEntries.length) {
      throw new Error('ZIP 压缩包内没有有效文件');
    }
    const cleanEntries = rawEntries.filter((e) => {
      const base = e.rel.split('/').pop() || '';
      return !e.rel.startsWith('__MACOSX/') && base !== '.DS_Store' && !base.startsWith('._');
    });
    if (!cleanEntries.length) {
      throw new Error('ZIP 压缩包内没有有效主题文件');
    }
    let commonTop = '';
    let canStrip = true;
    for (const e of cleanEntries) {
      const idx = e.rel.indexOf('/');
      if (idx <= 0) { canStrip = false; break; }
      const top = e.rel.slice(0, idx);
      if (!commonTop) commonTop = top;
      else if (commonTop !== top) { canStrip = false; break; }
    }
    const files = [];
    let totalBytes = 0;
    for (const e of cleanEntries) {
      const rel = canStrip && commonTop ? e.rel.slice(commonTop.length + 1) : e.rel;
      if (!rel || rel.includes('/') || rel.includes('..')) {
        throw new Error(`自定义主题包仅支持扁平文件结构，包含非法路径: ${rel}`);
      }
      totalBytes += e.data.length;
      if (totalBytes > 7 * 1024 * 1024) {
        throw new Error('自定义主题包解压总大小超过 7 MiB 限制');
      }
      files.push({ name: rel, bytes: e.data });
    }
    const tjEntry = files.find((f) => f.name === 'theme.json');
    const epEntry = files.find((f) => f.name === 'epconfig.json');
    if (!tjEntry && !epEntry) {
      throw new Error('主题包缺少必需的 theme.json 或 epconfig.json');
    }

    let rawId = '';
    let displayName = '';
    if (tjEntry) {
      let doc;
      try {
        doc = JSON.parse(new TextDecoder().decode(tjEntry.bytes));
      } catch {
        throw new Error('theme.json 不是合法 JSON');
      }
      if (doc && typeof doc.id === 'string') rawId = doc.id;
      if (doc && typeof doc.name === 'string') displayName = doc.name;
    }
    if (!rawId) {
      rawId = (canStrip && commonTop) ? commonTop : file.name.replace(/\.zip$/i, '');
    }
    const themeId = rawId.toLowerCase().trim().replace(/[^a-z0-9_-]+/g, '_').replace(/^[_-]+|[_-]+$/g, '').slice(0, 23);
    if (!/^[a-z0-9_-]{1,23}$/.test(themeId)) {
      throw new Error(`无法解析合法主题 ID（需 1..23 位 [a-z0-9_-]）: ${rawId}`);
    }

    const sdOnly = isDeviceSdOnly();
    const themesRoot = sdOnly ? 'sd/themes' : 'themes';
    const themesDisp = sdOnly ? '0:/themes' : '1:/themes';
    await client.fileMkdir(themesRoot, true).catch(() => {});
    await client.fileMkdir(`${themesRoot}/${themeId}`, true).catch(() => {});
    for (let i = 0; i < files.length; i++) {
      const f = files[i];
      const pct = Math.round(15 + (i / Math.max(1, files.length)) * 75);
      setProgress('themes', true, pct, `正在推送自定义主题 ${themesDisp}/${themeId}/${f.name} (${i + 1}/${files.length})…`);
      await client.filePut(`${themesRoot}/${themeId}/${f.name}`, f.bytes);
    }
    appendCli(`[主题包] 已推送自定义主题 ${displayName || themeId} (${files.length} 个文件) 至 ${themesDisp}/${themeId}/`);

    setProgress('themes', true, 95, `正在切换并重载主题 ${displayName || themeId}…`);
    await client.execCommand(`ui theme ${themeId}`, 5000);
    await client.execCommand('prts reload', 8000).catch(() => {});
    state.deviceThemeId = themeId;
    const off = OFFICIAL_THEMES.find((t) => t.id === themeId);
    state.deviceTheme = off ? off.index : -1;
    state.fmMetaCache.clear();
    setProgress('themes', true, 100, '自定义主题包导入完成！');
    setTimeout(() => setProgress('themes', false), 1500);
    renderThemesTab();
    toast(`已导入并应用自定义主题：${displayName || themeId} (${themeId})`);
  } catch (err) {
    setProgress('themes', false);
    toast(`导入自定义主题失败: ${err.message}`);
  }
}

async function fetchBranchAssetWithMirrors(branch, relPath, explicitUrl = '') {
  const rawUrl = explicitUrl || (isHttpUrl(relPath) ? relPath : `${RAW_BASE}/${branch}/${relPath}`);
  const urls = [];
  for (const m of FALLBACK_MIRRORS) {
    const u = applyMirrorWithPrefix(rawUrl, m);
    if (!urls.includes(u)) urls.push(u);
  }
  if (!urls.includes(rawUrl)) urls.push(rawUrl);
  if (!explicitUrl && !isHttpUrl(relPath)) {
    const jsdHost = 'cdn.' + 'jsdelivr.net';
    const jsdUrl = `https://${jsdHost}/gh/${REPO}@${branch}/${relPath}`;
    if (!urls.includes(jsdUrl)) urls.push(jsdUrl);
  }
  let lastErr = null;
  for (const u of urls) {
    try {
      const r = await fetch(u, { cache: 'no-store' });
      if (!r.ok) throw new Error(`HTTP ${r.status}`);
      return new Uint8Array(await r.arrayBuffer());
    } catch (e) {
      lastErr = e;
    }
  }
  throw lastErr || new Error(`下载失败: ${relPath || explicitUrl}`);
}

async function fetchRepoAssetWithMirrors(relPath) {
  return fetchBranchAssetWithMirrors('main', relPath);
}

export async function unpackThemeZipBuffer(arrayBuffer) {
  const rawEntries = await extractZipRawEntries(arrayBuffer);
  const cleanEntries = rawEntries.filter((e) => {
    const base = e.rel.split('/').pop() || '';
    return !e.rel.startsWith('__MACOSX/') && base !== '.DS_Store' && !base.startsWith('._');
  });
  if (!cleanEntries.length) {
    throw new Error('主题 pack.zip 内没有有效文件');
  }
  let commonTop = '';
  let canStrip = true;
  for (const e of cleanEntries) {
    const idx = e.rel.indexOf('/');
    if (idx <= 0) { canStrip = false; break; }
    const top = e.rel.slice(0, idx);
    if (!commonTop) commonTop = top;
    else if (commonTop !== top) { canStrip = false; break; }
  }
  const files = [];
  let totalBytes = 0;
  for (const e of cleanEntries) {
    const rel = canStrip && commonTop ? e.rel.slice(commonTop.length + 1) : e.rel;
    if (!rel || rel.includes('/') || rel.includes('..')) {
      throw new Error(`主题包包含非法路径: ${rel}`);
    }
    totalBytes += e.data.length;
    if (totalBytes > 7 * 1024 * 1024) {
      throw new Error('主题包解压总大小超过 7 MiB 限制');
    }
    files.push({ name: rel, bytes: e.data });
  }
  if (!files.some((f) => f.name === 'theme.json' || f.name === 'epconfig.json')) {
    throw new Error('主题包缺少必需的 theme.json 或 epconfig.json');
  }
  return files;
}

async function pushThemePacksToDevice(themeId, applyAfter = true) {
  if (!client.connected) return;
  const catalog = getMergedThemesCatalog();
  const targets = themeId === 'all'
    ? catalog.filter((t) => t.isOfficial)
    : catalog.filter((t) => t.id === themeId);
  if (!targets.length) return;

  try {
    const sdOnly = isDeviceSdOnly();
    const themesRoot = sdOnly ? 'sd/themes' : 'themes';
    const themesDisp = sdOnly ? '0:/themes' : '1:/themes';
    await client.fileMkdir(themesRoot, true).catch(() => {});
    for (let ti = 0; ti < targets.length; ti++) {
      const t = targets[ti];
      const basePct = Math.round((ti / Math.max(1, targets.length)) * 90);
      const spanPct = Math.max(10, Math.round(90 / Math.max(1, targets.length)));
      await client.fileMkdir(`${themesRoot}/${t.id}`, true).catch(() => {});

      let pushedViaStore = false;
      if (t.isStore && (t.pack_path || t.download_url)) {
        try {
          setProgress('themes', true, basePct + 2, `正在从 store-themes 拉取 ${t.name} (pack.zip)…`);
          const zipBytes = await fetchBranchAssetWithMirrors('store-themes', t.pack_path || `themes/${t.id}/pack.zip`, t.download_url || '');
          if (t.pack_sha256) {
            const gotSha = await sha256Hex(zipBytes);
            if (gotSha && gotSha.toLowerCase() !== String(t.pack_sha256).toLowerCase()) {
              throw new Error(`SHA-256 校验失败: got ${gotSha.slice(0, 12)}, want ${t.pack_sha256.slice(0, 12)}`);
            }
          }
          const files = await unpackThemeZipBuffer(zipBytes.buffer.slice(zipBytes.byteOffset, zipBytes.byteOffset + zipBytes.byteLength));
          for (let fi = 0; fi < files.length; fi++) {
            const pct = basePct + Math.round(((fi + 1) / Math.max(1, files.length)) * spanPct);
            setProgress('themes', true, pct, `正在推送 ${themesDisp}/${t.id}/${files[fi].name} (${fi + 1}/${files.length})…`);
            await client.filePut(`${themesRoot}/${t.id}/${files[fi].name}`, files[fi].bytes);
          }
          appendCli(`[主题包] 已推送 ${t.name} (${files.length} 个文件) 至 ${themesDisp}/${t.id}/`);
          pushedViaStore = true;
        } catch (storeErr) {
          if (!t.isOfficial) throw storeErr;
        }
      }

      if (!pushedViaStore) {
        const files = t.id === 'prts' ? [...THEME_PACK_FILES, 'pr_glitch.jpg'] : THEME_PACK_FILES;
        for (let fi = 0; fi < files.length; fi++) {
          const fname = files[fi];
          const pct = basePct + Math.round(((fi + 1) / Math.max(1, files.length)) * spanPct);
          setProgress('themes', true, pct, `正在拉取并推送 ${themesDisp}/${t.id}/${fname} (${fi + 1}/${files.length})…`);
          const bytes = await fetchRepoAssetWithMirrors(`assets/theme_packs/${t.id}/${fname}`);
          await client.filePut(`${themesRoot}/${t.id}/${fname}`, bytes);
        }
        appendCli(`[主题包] 已推送 ${t.name} (${files.length} 个文件) 至 ${themesDisp}/${t.id}/`);
      }
    }
    if (applyAfter && targets.length === 1) {
      const t = targets[0];
      setProgress('themes', true, 96, `正在切换并重载主题 ${t.name}…`);
      await client.execCommand(`ui theme ${t.id}`, 5000);
      await client.execCommand('prts reload', 8000).catch(() => {});
      state.deviceTheme = t.index;
      state.deviceThemeId = t.id;
    }
    state.fmMetaCache.clear();
    setProgress('themes', true, 100, '主题包推送完成！');
    setTimeout(() => setProgress('themes', false), 1500);
    renderThemesTab();
    toast(targets.length === 1 ? `已推送并应用主题：${targets[0].name}` : '已推送全部 6 套官方主题包');
  } catch (err) {
    setProgress('themes', false);
    toast(`推送主题包失败: ${err.message}`);
  }
}

// ---- Tab 5: File Manager (with Enriched Names & Lazy Thumbnails) ----

function fmSectionOfPath(dispPath) {
  const p = String(dispPath || '').replace(/\/+$/, '').toLowerCase();
  if (p.startsWith('1:/')) return p.slice(3);
  if (p.startsWith('0:/')) return p.slice(3);
  return p;
}

function fmImageMime(name) {
  const low = String(name || '').toLowerCase();
  if (low.endsWith('.jpg') || low.endsWith('.jpeg')) return 'image/jpeg';
  if (low.endsWith('.png')) return 'image/png';
  if (low.endsWith('.bmp')) return 'image/bmp';
  if (low.endsWith('.gif')) return 'image/gif';
  if (low.endsWith('.webp')) return 'image/webp';
  return '';
}

function lookupWebAppName(slug) {
  const low = String(slug || '').toLowerCase().trim();
  if (BUILTIN_APP_NAMES[low]) return BUILTIN_APP_NAMES[low];
  const hit = state.appsCatalog.find((a) => String(a.slug || '').toLowerCase() === low);
  return hit && hit.name ? hit.name : '';
}

async function loadThumbBlobUrl(relPath, mime) {
  if (state.fmThumbCache.has(relPath)) return state.fmThumbCache.get(relPath);
  const bytes = await client.fileGet(relPath);
  if (!bytes || !bytes.length || bytes.length > 2 * 1024 * 1024) return '';
  const url = URL.createObjectURL(new Blob([bytes], { type: mime || 'image/jpeg' }));
  state.fmThumbCache.set(relPath, url);
  return url;
}

function applyRowEnrichment(row, meta) {
  if (!row || !meta) return;
  const titleEl = row.querySelector('.fm-display-name');
  const subEl = row.querySelector('.fm-sub');
  const thumbSlot = row.querySelector('.fm-thumb-slot');
  if (titleEl && meta.displayName) {
    titleEl.textContent = meta.displayName;
  }
  if (subEl) {
    const parts = [];
    if (meta.subtitle) parts.push(meta.subtitle);
    if (meta.rawName && meta.displayName && meta.displayName !== meta.rawName) parts.push(meta.rawName);
    subEl.textContent = parts.join(' · ');
  }
  if (thumbSlot && meta.thumbUrl) {
    thumbSlot.innerHTML = `<img class="fm-thumb" src="${meta.thumbUrl}" alt="">`;
  }
}

async function enrichFileManagerRows(seq, section, entries, rowByPath) {
  const decoder = new TextDecoder();
  for (const e of entries) {
    if (seq !== state.fmLoadSeq || !client.connected) return;
    const row = rowByPath.get(e.path);
    if (!row) continue;

    try {
      if (!e.isDir && section === 'dispimg') {
        const mime = fmImageMime(e.name);
        if (mime) {
          const thumbUrl = await loadThumbBlobUrl(e.relPath, mime);
          if (seq === state.fmLoadSeq && thumbUrl) {
            applyRowEnrichment(row, { thumbUrl });
          }
        }
        continue;
      }

      if (!e.isDir && section === 'apps' && /\.epapp$/i.test(e.name)) {
        const dn = lookupWebAppName(e.name.replace(/\.epapp$/i, ''));
        if (dn) applyRowEnrichment(row, { displayName: dn, rawName: e.name });
        continue;
      }

      if (!e.isDir) continue;
      if (section !== 'assets' && section !== 'apps' && section !== 'themes') continue;

      if (state.fmMetaCache.has(e.path)) {
        applyRowEnrichment(row, state.fmMetaCache.get(e.path));
        continue;
      }

      const meta = { displayName: '', subtitle: '', rawName: e.name, thumbUrl: '' };
      if (section === 'assets') {
        try {
          const raw = await client.fileGet(`${e.relPath}/epconfig.json`);
          const cfg = JSON.parse(decoder.decode(raw));
          if (cfg && cfg.name) meta.displayName = String(cfg.name).trim();
          if (cfg && cfg.description) meta.subtitle = String(cfg.description).trim();
        } catch (_) {}
        for (const cand of ['intro.jpg', 'icon.png', 'cover.jpg']) {
          try {
            const url = await loadThumbBlobUrl(`${e.relPath}/${cand}`, fmImageMime(cand));
            if (url) { meta.thumbUrl = url; break; }
          } catch (_) {}
        }
      } else if (section === 'apps') {
        meta.displayName = lookupWebAppName(e.name);
        try {
          const raw = await client.fileGet(`${e.relPath}/manifest.json`);
          const mf = JSON.parse(decoder.decode(raw));
          if (mf && mf.name) meta.displayName = String(mf.name).trim();
          if (mf && mf.desc) meta.subtitle = String(mf.desc).trim();
        } catch (_) {}
        try {
          const url = await loadThumbBlobUrl(`${e.relPath}/icon.png`, 'image/png');
          if (url) meta.thumbUrl = url;
        } catch (_) {}
      } else if (section === 'themes') {
        const known = OFFICIAL_THEMES.find((t) => t.id === e.name.toLowerCase());
        if (known) {
          meta.displayName = known.name;
          meta.subtitle = `彩蛋：${known.egg}`;
        }
        try {
          const raw = await client.fileGet(`${e.relPath}/theme.json`);
          const tj = JSON.parse(decoder.decode(raw));
          if (tj && tj.name) meta.displayName = String(tj.name).trim();
          if (tj && tj.easter_egg_name) meta.subtitle = `彩蛋：${String(tj.easter_egg_name).trim()}`;
        } catch (_) {}
        for (const cand of ['boot_logo.png', 'intro.jpg']) {
          try {
            const url = await loadThumbBlobUrl(`${e.relPath}/${cand}`, fmImageMime(cand));
            if (url) { meta.thumbUrl = url; break; }
          } catch (_) {}
        }
      }

      state.fmMetaCache.set(e.path, meta);
      if (seq === state.fmLoadSeq) {
        applyRowEnrichment(row, meta);
      }
    } catch (_) {}
  }
}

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
  const seq = ++state.fmLoadSeq;
  try {
    const res = await client.listEntries(rawPath);
    if (seq !== state.fmLoadSeq) return;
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
    const section = fmSectionOfPath(state.fmPath);
    const rowByPath = new Map();
    tbody.innerHTML = '';
    for (const e of res.entries) {
      const tr = document.createElement('tr');
      const cached = state.fmMetaCache.get(e.path);
      const tag = e.isDir ? (section === 'assets' ? 'OP' : section === 'apps' ? 'APP' : section === 'themes' ? 'THM' : 'DIR') : (fmImageMime(e.name) ? 'IMG' : 'FILE');
      const dispName = (cached && cached.displayName) || e.name;
      const subText = cached
        ? [cached.subtitle, cached.displayName && cached.displayName !== e.name ? e.name : ''].filter(Boolean).join(' · ')
        : '';
      const thumbHtml = cached && cached.thumbUrl
        ? `<img class="fm-thumb" src="${cached.thumbUrl}" alt="">`
        : `<span class="fm-thumb-ph">${tag}</span>`;

      tr.innerHTML = `
        <td>
          <div class="fm-item">
            <span class="fm-thumb-slot">${thumbHtml}</span>
            <div class="fm-meta">
              <span class="file-name ${e.isDir ? 'dir' : ''}" data-fm-open="${escapeHtml(e.path)}" data-fm-isdir="${e.isDir ? '1' : '0'}">
                <span class="fm-display-name">${escapeHtml(dispName)}</span>
              </span>
              <span class="fm-sub">${escapeHtml(subText)}</span>
              ${e.protected ? '<span><span class="badge warn">系统保护</span></span>' : ''}
            </div>
          </div>
        </td>
        <td style="font-family:var(--mono);color:var(--muted)">${e.isDir ? 'DIR' : fmtSize(e.size)}</td>
        <td>
          <div class="row">
            ${!e.isDir ? `<button type="button" class="sm" data-fm-dl="${escapeHtml(e.relPath)}" data-fm-name="${escapeHtml(e.name)}">下载</button>` : ''}
            <button type="button" class="sm danger" data-fm-del="${escapeHtml(e.path)}" data-fm-isdir="${e.isDir ? '1' : '0'}" ${e.protected ? 'disabled title="受保护系统文件禁止删除"' : ''}>删除</button>
          </div>
        </td>
      `;
      tbody.appendChild(tr);
      rowByPath.set(e.path, tr);
    }

    if (section === 'assets' || section === 'apps' || section === 'themes' || section === 'dispimg') {
      void enrichFileManagerRows(seq, section, res.entries, rowByPath);
    }
  } catch (err) {
    toast(`读取目录失败: ${err.message}`);
  }
}

// ---- Tab 6: Unified Firmware Loader (OTA + WebUSB FEL 8s Flasher) & Cloud Releases API ----

async function handleLoadedFirmwareBytes(fwName, rawAb) {
  const badge = $('fw-loaded-badge');
  const label = $('ota-file-label');
  badge.textContent = '解析校验中…';
  badge.className = 'badge info';

  let fwBytes;
  let finalName = fwName;
  if (/\.zip$/i.test(fwName)) {
    const entries = await extractZipRawEntries(rawAb);
    const epuEntry = entries.find((e) => /\.epu$/i.test(e.rel));
    const epfwEntry = entries.find((e) => /\.epfw$/i.test(e.rel) && !/bootloader/i.test(e.rel));
    const picked = epuEntry || epfwEntry;
    if (!picked) {
      throw new Error('ZIP 固件包内未找到 .epu 或 .epfw 文件');
    }
    fwBytes = picked.data;
    finalName = `${fwName} -> ${picked.rel}`;
  } else {
    fwBytes = rawAb instanceof Uint8Array ? rawAb : new Uint8Array(rawAb);
  }

  const pkg = parseEPU(fwBytes);
  state.loadedFw = { name: finalName, bytes: pkg.raw, pkg };
  const blDesc = pkg.blSize > 0 ? `含中文 Bootloader (${Math.round(pkg.blSize / 1024)} KiB)` : '不含 Bootloader（仅支持 OTA）';
  badge.textContent = `${pkg.releaseTag || '已校验'} · ${fmtSize(pkg.raw.length)}`;
  badge.className = 'badge ok';
  label.textContent = `已加载：${finalName} · ${pkg.isEPU ? '通用 EPU1' : '单槽 EPFW'} · ${blDesc}`;
  $('ota-log').textContent = `[固件就绪] ${pkg.releaseTag} (${fmtSize(pkg.raw.length)}) · ${blDesc}`;
  $('fel-log').textContent = pkg.isEPU
    ? `[FEL 固件就绪] ${pkg.releaseTag} (${fmtSize(pkg.raw.length)}) · ${blDesc}，连接 FEL 芯片后即可开始 8 秒线刷。`
    : '[提示] 当前为单槽 .epfw，FEL 8 秒线刷需要完整 epass-universal.epu。';
  updateConnectionUI();
  toast(`固件校验通过: ${pkg.releaseTag}`);
}

async function handleSelectedFirmwareFile(file) {
  try {
    const rawAb = await file.arrayBuffer();
    await handleLoadedFirmwareBytes(file.name, rawAb);
  } catch (err) {
    state.loadedFw = null;
    $('fw-loaded-badge').textContent = '解析失败';
    $('fw-loaded-badge').className = 'badge danger';
    $('ota-file-label').textContent = `固件解析失败：${err.message}`;
    updateConnectionUI();
    toast(`固件无效: ${err.message}`);
  }
}

function renderHubReleaseSelector() {
  const sel = $('fw-release-select');
  if (!sel) return;
  const list = Array.isArray(state.hubReleases) ? state.hubReleases : [];
  if (!list.length) {
    sel.style.display = 'none';
    sel.innerHTML = '';
    return;
  }
  sel.innerHTML = list.map((rel, idx) => {
    const tag = rel.tag || '';
    const suffix = idx === 0 ? '（最新）' : '（上一版本）';
    return `<option value="${escapeHtml(tag)}">${escapeHtml(tag)}${suffix}</option>`;
  }).join('');
  if (state.selectedReleaseTag && list.some((r) => r.tag === state.selectedReleaseTag)) {
    sel.value = state.selectedReleaseTag;
  } else {
    state.selectedReleaseTag = list[0].tag || '';
    sel.value = state.selectedReleaseTag;
  }
  sel.style.display = 'inline-block';
}

async function loadHubReleases() {
  const hubBase = resolveActiveHubBase();
  if (hubBase === null) {
    state.hubReleases = [];
    renderHubReleaseSelector();
    return [];
  }
  try {
    const resp = await fetchWithTimeout(`${hubBase}/api/v1/releases.json`, { cache: 'no-store' }, HUB_FAST_TIMEOUT_MS);
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const data = await resp.json();
    const list = Array.isArray(data && data.releases) ? data.releases : [];
    state.hubReleases = list;
    renderHubReleaseSelector();
    return list;
  } catch {
    state.hubReleases = [];
    renderHubReleaseSelector();
    return [];
  }
}

function pickFirmwareFromHubRelease(rel, variant = 'standard') {
  const files = Array.isArray(rel && rel.files) ? rel.files : [];
  const wantLite = String(variant || 'standard').toLowerCase() === 'lite';
  if (wantLite) {
    return (
      files.find((f) => f.kind === 'epu' && f.variant === 'lite') ||
      files.find((f) => /epass-universal-lite\.epu$/i.test(f.name)) ||
      files.find((f) => f.kind === 'bundle' && f.variant === 'lite') ||
      files.find((f) => /Firmware-Lite.*\.zip$/i.test(f.name)) ||
      files.find((f) => /\.epu$/i.test(f.name) && /lite/i.test(f.name)) ||
      null
    );
  }
  return (
    files.find((f) => f.kind === 'epu' && f.variant !== 'lite') ||
    files.find((f) => /epass-universal\.epu$/i.test(f.name) && !/lite/i.test(f.name)) ||
    files.find((f) => f.kind === 'bundle' && f.variant !== 'lite') ||
    files.find((f) => /Firmware-Standard.*\.zip$/i.test(f.name)) ||
    files.find((f) => /\.epu$/i.test(f.name) && !/lite/i.test(f.name)) ||
    null
  );
}

function updateFwVariantUI() {
  const isLite = state.fwVariant === 'lite';
  document.querySelectorAll('#fw-variant-seg button').forEach((b) => {
    b.classList.toggle('active', b.dataset.fwVariant === state.fwVariant);
  });
  const btn = $('btn-fetch-latest-fw');
  if (btn) {
    btn.textContent = isLite ? '一键在线拉取最新 B0.1 精简版固件' : '一键在线拉取最新标准版固件';
  }
}

async function downloadFirmwareBufferWithProgress(url, name, expectedSize, stagePrefix) {
  const r = await fetch(url, { cache: 'no-store' });
  if (!r.ok) throw new Error(`HTTP ${r.status}`);
  const total = Number(r.headers.get('content-length') || expectedSize || 0);
  if (r.body && r.body.getReader) {
    const reader = r.body.getReader();
    const chunks = [];
    let got = 0;
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      chunks.push(value);
      got += value.length;
      const pct = total > 0 ? Math.min(92, 12 + Math.round((got / total) * 80)) : 55;
      setProgress('fw-fetch', true, pct, `${stagePrefix} ${name} (${fmtSize(got)}${total ? ' / ' + fmtSize(total) : ''})…`);
    }
    const out = new Uint8Array(got);
    let off = 0;
    for (const c of chunks) { out.set(c, off); off += c.length; }
    return out.buffer;
  }
  return await r.arrayBuffer();
}

async function fetchLatestFirmware(variant = state.fwVariant) {
  const wantLite = String(variant || 'standard').toLowerCase() === 'lite';
  const variantLabel = wantLite ? '大屏精简版 (Lite · B0.1)' : '标准完整版 (Standard)';
  const btn = $('btn-fetch-latest-fw');
  if (btn) btn.disabled = true;
  setProgress('fw-fetch', true, 5, `正在查询${variantLabel}固件…`);
  try {
    // 1. Prefer self-hosted Hub /api/v1/releases.json (supports variant + latest/previous selection).
    if (resolveActiveHubBase() !== null) {
      const releases = state.hubReleases.length ? state.hubReleases : await loadHubReleases();
      const targetRel = releases.find((r) => r.tag === state.selectedReleaseTag) || releases[0];
      const hubPick = pickFirmwareFromHubRelease(targetRel, wantLite ? 'lite' : 'standard');
      if (hubPick && hubPick.url) {
        try {
          setProgress('fw-fetch', true, 12, `正在从官方镜像下载 ${targetRel.tag} · ${hubPick.name}…`);
          const hubBuf = await downloadFirmwareBufferWithProgress(hubPick.url, hubPick.name, hubPick.size, '正在从官方镜像下载');
          if (hubPick.sha256) {
            const gotSha = await sha256Hex(new Uint8Array(hubBuf));
            if (gotSha && gotSha.toLowerCase() !== String(hubPick.sha256).toLowerCase()) {
              throw new Error('官方镜像固件 SHA-256 校验不匹配');
            }
          }
          setProgress('fw-fetch', true, 96, '正在校验 CRC32 并解析固件包…');
          await handleLoadedFirmwareBytes(hubPick.name, hubBuf);
          setProgress('fw-fetch', true, 100, `已从官方镜像拉取 ${targetRel.tag} · ${hubPick.name}`);
          setTimeout(() => setProgress('fw-fetch', false), 1500);
          return;
        } catch {
          // Hub unreachable or failed -> seamlessly fall back to GitHub Releases.
        }
      }
    }

    // 2. Fallback: GitHub Releases API + fallback proxy mirrors.
    setProgress('fw-fetch', true, 8, `正在查询 GitHub Releases 最新${variantLabel}固件…`);
    const resp = await fetch(GH_API_LATEST, {
      headers: { Accept: 'application/vnd.github+json' },
      cache: 'no-store',
    });
    if (!resp.ok) throw new Error(`GitHub API HTTP ${resp.status}`);
    const rel = await resp.json();
    const assets = Array.isArray(rel.assets) ? rel.assets : [];
    const pick = wantLite
      ? (
          assets.find((a) => /epass-universal-lite\.epu$/i.test(a.name)) ||
          assets.find((a) => /OTA.*lite.*\.epu$/i.test(a.name)) ||
          assets.find((a) => /Firmware-Lite.*\.zip$/i.test(a.name)) ||
          assets.find((a) => /\.epu$/i.test(a.name) && /lite/i.test(a.name))
        )
      : (
          assets.find((a) => /epass-universal\.epu$/i.test(a.name) && !/lite/i.test(a.name)) ||
          assets.find((a) => /OTA.*\.epu$/i.test(a.name) && !/lite/i.test(a.name)) ||
          assets.find((a) => /Firmware-Standard.*\.zip$/i.test(a.name)) ||
          assets.find((a) => /\.epu$/i.test(a.name) && !/lite/i.test(a.name))
        );
    if (!pick) {
      throw new Error(`最新 Release 中未找到${variantLabel} .epu / .zip 附件`);
    }

    const candidates = [];
    if (state.mirror && !isHubMirror(state.mirror)) candidates.push(applyMirror(pick.browser_download_url));
    for (const m of FALLBACK_MIRRORS) {
      const u = applyMirrorWithPrefix(pick.browser_download_url, m);
      if (!candidates.includes(u)) candidates.push(u);
    }
    candidates.push(pick.browser_download_url);

    let dlBuf = null;
    let lastErr = null;
    for (let i = 0; i < candidates.length; i++) {
      const url = candidates[i];
      try {
        setProgress('fw-fetch', true, 12, `正在下载 ${pick.name} (通道 ${i + 1}/${candidates.length})…`);
        dlBuf = await downloadFirmwareBufferWithProgress(url, pick.name, pick.size, '正在下载');
        break;
      } catch (e) {
        lastErr = e;
      }
    }
    if (!dlBuf) throw lastErr || new Error('所有下载通道均失败');

    setProgress('fw-fetch', true, 96, '正在校验 CRC32 并解析固件包…');
    await handleLoadedFirmwareBytes(pick.name, dlBuf);
    setProgress('fw-fetch', true, 100, `已在线拉取并校验 ${pick.name}`);
    setTimeout(() => setProgress('fw-fetch', false), 1500);
  } catch (err) {
    setProgress('fw-fetch', false);
    toast(`在线拉取${variantLabel}固件失败: ${err.message}`);
  } finally {
    if (btn) btn.disabled = false;
  }
}

async function runOTAFlow() {
  if (!client.connected || !state.loadedFw) return;
  if (!confirm(`确定上传「${state.loadedFw.pkg.releaseTag}」并刷写到非活动 A/B 槽位吗？\n\n刷写期间请勿拔掉 USB 线。`)) return;

  const logEl = $('ota-log');
  const appendOta = (line) => {
    logEl.textContent += `\n${line}`;
    logEl.scrollTop = logEl.scrollHeight;
  };
  logEl.textContent = `[OTA] 准备上传 ${state.loadedFw.pkg.releaseTag} (${fmtSize(state.loadedFw.bytes.length)})…`;
  $('btn-ota-start').disabled = true;
  $('btn-ota-reboot').style.display = 'none';

  try {
    setProgress('ota', true, 2, '创建 1:/update 目录…');
    await client.fileMkdir('update', true).catch(() => {});

    await client.filePut('update/epass-universal.epu', state.loadedFw.bytes, (done, total) => {
      const pct = total > 0 ? Math.round((done / total) * 80) : 80;
      setProgress('ota', true, pct, `正在上传固件 (${fmtSize(done)} / ${fmtSize(total)})…`);
    });
    appendOta('[OTA] 上传完成，执行 ota flash 1:/update/epass-universal.epu …');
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
    $('btn-ota-start').disabled = !(client.connected && state.loadedFw);
  }
}

async function connectFelDevice() {
  const logEl = $('fel-log');
  try {
    await felClient.connect({ allowAny: false });
    const ver = await felClient.verifyDevice();
    state.felInfo = ver;
    updateFelUI();
    logEl.textContent = `[WebUSB FEL] 握手成功：${ver.socName} (ChipID=0x${ver.chipID.toString(16).padStart(8, '0')}, Proto=0x${ver.protocol.toString(16).padStart(4, '0')})`;
    const uidInfo = await felClient.readSpinandSerial(ver);
    if (uidInfo && uidInfo.serial) {
      ver.serial = uidInfo.serial;
      ver.jedecHex = uidInfo.jedecHex || '';
      state.felInfo = ver;
      updateFelUI();
      logEl.textContent += `\n[WebUSB FEL] 设备序列号: ${ver.serial}${ver.jedecHex ? ` (SPI-NAND JEDEC=${ver.jedecHex})` : ''}`;
    }
    toast(`已连接全志 FEL 芯片: ${ver.socName}${ver.serial ? ` (${ver.serial})` : ''}`);
  } catch (err) {
    if (err && err.name === 'NotFoundError') return;
    logEl.textContent = `[WebUSB FEL 连接失败] ${err.message}\n提示：请拔出 TF 卡、按住 FEL 键上电，并在 Windows 下确认 1F3A:EFE8 已绑定 WinUSB 驱动。`;
    toast(`FEL 连接失败: ${err.message}`);
    updateFelUI();
  }
}

async function runFelFlashFlow() {
  if (!felClient.connected || !state.loadedFw || !state.loadedFw.pkg.isEPU) return;
  const factoryClean = $('fel-erase-all').checked;
  const preconfig = $('fel-preconfig').checked;
  const screenType = Number($('fel-screen-type').value || 0);
  const selectedThemeId = String(state.felThemeId || 'prts').toLowerCase().trim() || 'prts';
  const themeChoice = getFelThemeChoices().find((t) => t.id === selectedThemeId);
  const themeLabel = themeChoice ? `${themeChoice.name} (${selectedThemeId})` : selectedThemeId;
  const opts = {
    factoryClean,
    preconfig,
    boardRev: Number($('fel-board-rev').value || 3),
    screenType,
    swapBR: defaultSwapBRForScreen(screenType),
    bootMode: Number($('fel-boot-mode').value || 1),
    brightness: Number($('fel-brightness').value || 6),
    uiTheme: themeChoice && themeChoice.index >= 0 ? themeChoice.index : 0xff,
    themeId: selectedThemeId,
    themePack: null,
  };
  if (
    !confirm(
      `确定启动 WebUSB FEL 8 秒极速线刷吗？\n\n固件：${state.loadedFw.pkg.releaseTag}\n整片擦除：${factoryClean ? '是（清空板载数据）' : '否（保留数据升级）'}\n硬件与主题预配置：${preconfig ? `启用（预置主题：${themeLabel}）` : `关闭${selectedThemeId !== 'prts' ? `（仍写入外置主题：${themeLabel}）` : ''}`}`
    )
  ) {
    return;
  }

  const prevFelInfo = state.felInfo;
  const logEl = $('fel-log');
  const appendFelLog = (line) => {
    if (!line) return;
    logEl.textContent += `\n${line}`;
    logEl.scrollTop = logEl.scrollHeight;
  };
  logEl.textContent = `[WebUSB FEL] 开始 8 秒极速线刷 ${state.loadedFw.pkg.releaseTag}（主题=${selectedThemeId}）…`;
  $('btn-fel-flash').disabled = true;
  try {
    if (selectedThemeId !== 'prts') {
      setProgress('fel', true, 2, `正在准备外置主题包 ${selectedThemeId} (TPK1)…`);
      opts.themePack = await prepareFelThemePack(selectedThemeId, appendFelLog);
    }
    const flashRes = await felClient.flashSpinand(state.loadedFw.bytes, opts, (pct, stage, line) => {
      setProgress('fel', true, pct, stage);
      appendFelLog(line);
    });
    const serial = (flashRes && flashRes.serial) || (prevFelInfo && prevFelInfo.serial) || '';
    if (serial) {
      const boardNames = { 0: 'v0.2', 1: 'v0.3', 2: 'v0.5', 3: 'v0.6', 4: 'B0.1 (10"价签)' };
      const screenNames = { 0: 'laowu', 1: 'hsd', 2: 'boe', 5: 'hg4274', 6: 'lcd10' };
      const fwTag = (flashRes && flashRes.releaseTag) || state.loadedFw.pkg.releaseTag || '';
      let hwModel = boardNames[opts.boardRev] || 'v0.6';
      if (/lite/i.test(fwTag) && opts.boardRev !== 4) hwModel += ' (Lite)';
      if (reportWebFelTelemetry({
        serial,
        fwVersion: fwTag,
        hwModel,
        screenType: screenNames[opts.screenType] || 'laowu',
        activeThemeId: selectedThemeId,
      })) {
        appendFelLog(`[遥测登记] 已向服务器登记烧录设备 ${serial}`);
      }
    }
    state.felInfo = null;
    updateFelUI();
    toast('WebUSB FEL 8 秒线刷完成！设备正在重启');
  } catch (err) {
    appendFelLog(`[WebUSB FEL 失败] ${err.message}`);
    setProgress('fel', false);
    toast(`FEL 线刷失败: ${err.message}`);
    updateFelUI();
  }
}

function isIgnoredReleaseMetaFile(name, kind) {
  const k = String(kind || '').toLowerCase();
  const n = String(name || '');
  if (k === 'metadata') return true;
  if (/^(SHA256SUMS|update-manifest\.json)/i.test(n)) return true;
  if (/\.(sha256|sig|asc|txt)$/i.test(n)) return true;
  return false;
}

function classifyReleaseAsset(name, kind = '', url = '') {
  const n = String(name || '');
  const k = String(kind || '').toLowerCase();
  const u = String(url || '');
  const isNodeB = /repository\.ikarosr\.top|:18443/i.test(u);

  if (/Desktop-Win64/i.test(n)) {
    return {
      label: 'Windows 桌面工具箱（推荐）',
      note: '免浏览器多设备刷机、传图与文件管理',
      group: 'client',
      order: 10,
      recommended: true,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Studio-Win64.*Setup\.exe$/i.test(n)) {
    return {
      label: 'ArkEPass Studio 素材工坊（安装包）',
      note: '可视化干员素材制作与视频转码 · B 机高速直链',
      group: 'client',
      order: 20,
      recommended: false,
      nodeBadge: 'B 机高速直链',
    };
  }
  if (/Studio-Win64.*Portable\.zip$/i.test(n)) {
    return {
      label: 'ArkEPass Studio 素材工坊（绿色便携版）',
      note: '免安装解压即用 · 支持离线素材打包',
      group: 'client',
      order: 25,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Studio/i.test(n) || k === 'studio') {
    return {
      label: 'ArkEPass Studio 素材工坊',
      note: '可视化干员素材与主题制作工具',
      group: 'client',
      order: 28,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Android.*\.apk$/i.test(n) || k === 'apk') {
    return {
      label: 'Android 配套端（APK）',
      note: '手机 OTG 直连管理干员、主题与固件',
      group: 'client',
      order: 30,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Desktop-Linux.*arm64/i.test(n)) {
    return {
      label: 'Linux 桌面工具箱（arm64）',
      note: 'Jetson Ubuntu20.04 实测',
      group: 'client',
      order: 42,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Desktop-Linux.*(amd64|x86_64)/i.test(n)) {
    return {
      label: 'Linux 桌面工具箱（amd64）',
      note: 'Linux x86_64 原生桌面客户端',
      group: 'client',
      order: 40,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Desktop-Linux/i.test(n)) {
    return {
      label: 'Linux 桌面工具箱',
      note: 'Linux 原生桌面客户端',
      group: 'client',
      order: 45,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (k === 'toolbox') {
    return {
      label: '桌面工具箱客户端',
      note: '原生桌面管理工具',
      group: 'client',
      order: 50,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Firmware-Standard/i.test(n)) {
    return {
      label: '标准完整版离线固件包 (.zip)',
      note: '适用于 v0.2–v0.6 标准屏幕设备（免解压直接拖入刷机）',
      group: 'firmware',
      order: 110,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/Firmware-Lite/i.test(n)) {
    return {
      label: '大屏精简版离线固件包 (.zip)',
      note: '适用于 B0.1 10" 价签等精简存储设备',
      group: 'firmware',
      order: 120,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/epass-universal-lite\.epu$/i.test(n) || (k === 'epu' && /lite/i.test(n))) {
    return {
      label: '大屏精简版固件 (.epu)',
      note: '单文件 OTA / FEL 线刷固件',
      group: 'firmware',
      order: 130,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/epass-universal\.epu$/i.test(n) || k === 'epu') {
    return {
      label: '标准完整版固件 (.epu)',
      note: '单文件 OTA / FEL 线刷固件',
      group: 'firmware',
      order: 125,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (/sdcard/i.test(n) || k === 'sdcard') {
    return {
      label: 'SD 卡启动/离线镜像',
      note: '用于纯 SD 卡模式烧录启动',
      group: 'firmware',
      order: 140,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  if (k === 'bundle') {
    return {
      label: '离线固件包',
      note: '完整离线刷机资源包',
      group: 'firmware',
      order: 145,
      recommended: false,
      nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
    };
  }
  return {
    label: '发行附件',
    note: '',
    group: 'other',
    order: 200,
    recommended: false,
    nodeBadge: isNodeB ? 'B 机高速直链' : '国内高速直链',
  };
}

function friendlyReleaseAssetLabel(name, kind) {
  return classifyReleaseAsset(name, kind).label;
}

function renderClientDownloadCard(item, sourceKind) {
  const badgeText = sourceKind === 'hub'
    ? (item.meta.nodeBadge || '国内高速直链')
    : 'GitHub 备用线路';
  const badgeCls = item.meta.recommended ? 'badge ok' : 'badge info';
  const cardCls = item.meta.recommended ? 'dl-item recommended' : 'dl-item';
  return `<div class="${cardCls}">
    <div class="dl-item-main">
      <div class="dl-item-head">
        <span class="dl-item-title">${escapeHtml(item.meta.label)}</span>
        <span class="${badgeCls}">${escapeHtml(badgeText)}</span>
      </div>
      ${item.meta.note ? `<div class="dl-item-note">${escapeHtml(item.meta.note)}</div>` : ''}
      <div class="dl-item-file">
        <span class="dl-item-name">${escapeHtml(item.name)}</span>
        <span class="dl-item-size">${fmtSize(item.size)}</span>
      </div>
    </div>
    <div class="dl-item-act">
      <a href="${escapeHtml(item.url)}" target="_blank" rel="noopener">
        <button type="button" class="sm ${item.meta.recommended ? 'primary' : ''}">高速下载 ↗</button>
      </a>
    </div>
  </div>`;
}

async function loadClientDownloadsModal(forceRefresh = false) {
  const tagEl = $('dl-modal-tag');
  const srcEl = $('dl-modal-source');
  const contentEl = $('dl-modal-content');
  const fbLink = $('dl-gh-fallback');
  const refreshBtn = $('btn-dl-refresh');
  if (!contentEl) return;

  if (refreshBtn) refreshBtn.disabled = true;
  if (tagEl) tagEl.textContent = '正在查询最新版本…';
  if (srcEl) srcEl.textContent = '正在连接官方 A/B 镜像节点…';
  contentEl.innerHTML = '<div class="card-sub">正在加载最新客户端与离线固件列表…</div>';

  try {
    let releaseTag = '';
    let pubDate = '—';
    let releaseUrl = GH_RELEASES_PAGE;
    let sourceKind = 'hub';
    let rawFiles = [];

    if (resolveActiveHubBase() !== null) {
      const hubReleases = (!forceRefresh && state.hubReleases.length > 0)
        ? state.hubReleases
        : await loadHubReleases();
      if (hubReleases.length > 0) {
        const latest = hubReleases[0];
        releaseTag = latest.tag || latest.name || 'Latest';
        pubDate = latest.published_at ? new Date(latest.published_at).toLocaleString() : '—';
        releaseUrl = latest.release_url || GH_RELEASES_PAGE;
        sourceKind = 'hub';
        rawFiles = (Array.isArray(latest.files) ? latest.files : [])
          .filter((f) => f && f.url && !isIgnoredReleaseMetaFile(f.name, f.kind))
          .map((f) => ({
            name: f.name,
            kind: f.kind || '',
            size: f.size || 0,
            url: f.url,
            meta: classifyReleaseAsset(f.name, f.kind, f.url),
          }));
      }
    }

    if (rawFiles.length === 0) {
      sourceKind = 'github';
      const resp = await fetch(GH_API_LATEST, {
        headers: { Accept: 'application/vnd.github+json' },
        cache: 'no-store',
      });
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      const rel = await resp.json();
      releaseTag = rel.tag_name || rel.name || 'Latest';
      pubDate = rel.published_at ? new Date(rel.published_at).toLocaleString() : '—';
      releaseUrl = rel.html_url || GH_RELEASES_PAGE;
      const assets = Array.isArray(rel.assets) ? rel.assets : [];
      rawFiles = assets
        .filter((a) => a && a.browser_download_url && !isIgnoredReleaseMetaFile(a.name, ''))
        .map((a) => {
          const url = applyMirror(a.browser_download_url);
          return {
            name: a.name,
            kind: '',
            size: a.size || 0,
            url,
            meta: classifyReleaseAsset(a.name, '', url),
          };
        });
    }

    rawFiles.sort((a, b) => (a.meta.order - b.meta.order) || a.name.localeCompare(b.name));
    const clients = rawFiles.filter((x) => x.meta.group === 'client');
    const firmwares = rawFiles.filter((x) => x.meta.group === 'firmware');
    const others = rawFiles.filter((x) => x.meta.group === 'other');

    if (tagEl) tagEl.textContent = `最新版本 ${releaseTag}`;
    if (srcEl) {
      srcEl.textContent = sourceKind === 'hub'
        ? `官方国内高速镜像 · 发布于 ${pubDate}`
        : `GitHub 备用通道 · 发布于 ${pubDate}`;
    }
    if (fbLink) fbLink.href = releaseUrl;

    let html = '';
    if (clients.length > 0) {
      html += '<div class="dl-section-hdr">01 // 客户端工具（桌面 / Studio / Android）</div>';
      html += `<div class="dl-list">${clients.map((c) => renderClientDownloadCard(c, sourceKind)).join('')}</div>`;
    } else {
      html += '<div class="card-sub">当前版本暂未检索到客户端包，请点击右下角备用线路查看 GitHub Releases。</div>';
    }

    const secondaryItems = [...firmwares, ...others];
    if (secondaryItems.length > 0) {
      html += `<details class="dl-fw-details">
        <summary class="dl-fw-summary">
          <span>02 // 离线固件包（标准版 / 精简版，共 ${secondaryItems.length} 项）</span>
          <span class="dl-fw-toggle-tip">点击展开</span>
        </summary>
        <div class="dl-list dl-fw-list">${secondaryItems.map((f) => renderClientDownloadCard(f, sourceKind)).join('')}</div>
      </details>`;
    }

    contentEl.innerHTML = html;
  } catch (err) {
    if (tagEl) tagEl.textContent = '加载失败';
    if (srcEl) srcEl.textContent = '未能连接镜像与 GitHub API';
    contentEl.innerHTML = `<div class="card-sub">获取下载列表失败：${escapeHtml(err.message)}。请点击「刷新」重试，或使用右下角备用线路前往 <a href="${GH_RELEASES_PAGE}" target="_blank" rel="noopener">GitHub Releases ↗</a> 下载。</div>`;
  } finally {
    if (refreshBtn) refreshBtn.disabled = false;
  }
}

async function loadCloudLatestRelease() {
  const box = $('ota-cloud-box');
  box.textContent = '正在查询离线固件归档…';
  try {
    if (resolveActiveHubBase() !== null) {
      const hubReleases = await loadHubReleases();
      if (hubReleases.length > 0) {
        const latest = hubReleases[0];
        const pubDate = latest.published_at ? new Date(latest.published_at).toLocaleString() : '—';
        let html = `<div class="kv-grid" style="margin-bottom:10px">
          <div class="kv"><div class="k">最新正式版本（官方镜像）</div><div class="v">${escapeHtml(latest.tag || '—')}</div></div>
          <div class="kv"><div class="k">发布时间</div><div class="v">${escapeHtml(pubDate)}</div></div>
          <div class="kv"><div class="k">归档版本</div><div class="v">${hubReleases.map((r) => escapeHtml(r.tag)).join(' / ')}</div></div>
        </div>`;
        let fwSections = 0;
        for (const r of hubReleases) {
          const files = (Array.isArray(r.files) ? r.files : [])
            .filter((f) => f && !isIgnoredReleaseMetaFile(f.name, f.kind) && classifyReleaseAsset(f.name, f.kind, f.url).group === 'firmware')
            .slice()
            .sort((a, b) => classifyReleaseAsset(a.name, a.kind, a.url).order - classifyReleaseAsset(b.name, b.kind, b.url).order);
          if (!files.length) continue;
          fwSections += 1;
          html += `<div class="card-sub" style="margin:8px 0 4px;font-weight:600">${escapeHtml(r.tag)}</div><div class="kv-grid">`;
          for (const f of files) {
            const label = friendlyReleaseAssetLabel(f.name, f.kind);
            html += `<div class="kv">
              <div class="k">${escapeHtml(label)} · ${fmtSize(f.size)}</div>
              <div class="row spread" style="margin-top:6px">
                <span style="font-family:var(--mono);font-size:11.5px;word-break:break-all">${escapeHtml(f.name)}</span>
                <a href="${escapeHtml(f.url)}" target="_blank" rel="noopener"><button type="button" class="sm primary">下载 ↗</button></a>
              </div>
            </div>`;
          }
          html += '</div>';
        }
        if (fwSections === 0) {
          html += '<div class="card-sub">当前归档中暂未检索到可下载的离线固件包。</div>';
        }
        html += '<div class="card-sub" style="margin-top:8px">提示：Standard / Lite 固件 <code>.zip</code> 或 <code>.epu</code> 可直接拖入本页最上方「统一固件加载区」刷入；桌面工具箱 / Studio / Android 客户端请点击右上角「客户端高速下载」。</div>';
        box.innerHTML = html;
        return;
      }
    }

    const resp = await fetch(GH_API_LATEST, {
      headers: { Accept: 'application/vnd.github+json' },
      cache: 'no-store',
    });
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const rel = await resp.json();
    const assets = Array.isArray(rel.assets) ? rel.assets : [];
    const pubDate = rel.published_at ? new Date(rel.published_at).toLocaleString() : '—';

    const interesting = assets
      .filter((a) => /\.(zip|tar\.gz|epu|bin|img)$/i.test(a.name) && !isIgnoredReleaseMetaFile(a.name, '') && classifyReleaseAsset(a.name, '', a.browser_download_url).group === 'firmware')
      .sort((a, b) => classifyReleaseAsset(a.name, '', a.browser_download_url).order - classifyReleaseAsset(b.name, '', b.browser_download_url).order);
    let html = `<div class="kv-grid" style="margin-bottom:10px">
      <div class="kv"><div class="k">最新正式版本</div><div class="v">${escapeHtml(rel.tag_name || rel.name || '—')}</div></div>
      <div class="kv"><div class="k">发布时间</div><div class="v">${escapeHtml(pubDate)}</div></div>
      <div class="kv"><div class="k">发布页</div><div class="v"><a href="${escapeHtml(rel.html_url || GH_RELEASES_PAGE)}" target="_blank" rel="noopener">GitHub Releases ↗</a></div></div>
    </div>`;

    if (interesting.length) {
      html += '<div class="kv-grid">';
      for (const a of interesting) {
        const dl = applyMirror(a.browser_download_url);
        const tagLabel = friendlyReleaseAssetLabel(a.name, '');

        html += `<div class="kv">
          <div class="k">${escapeHtml(tagLabel)} · ${fmtSize(a.size)}</div>
          <div class="row spread" style="margin-top:6px">
            <span style="font-family:var(--mono);font-size:11.5px;word-break:break-all">${escapeHtml(a.name)}</span>
            <a href="${escapeHtml(dl)}" target="_blank" rel="noopener"><button type="button" class="sm primary">下载 ↗</button></a>
          </div>
        </div>`;
      }
      html += '</div>';
    } else {
      html += '<div class="card-sub">当前版本暂未检索到离线固件包附件。</div>';
    }
    html += '<div class="card-sub" style="margin-top:8px">提示：下载 Standard / Lite 固件 <code>.zip</code> 后无需解压，直接拖入本页最上方「统一固件加载区」即可用于 OTA 或 FEL 8 秒线刷；客户端工具请点击右上角「客户端高速下载」。</div>';
    box.innerHTML = html;
  } catch (err) {
    box.innerHTML = `<div class="card-sub">查询离线固件归档失败：${escapeHtml(err.message)}。请稍后重试或直接访问 <a href="${GH_RELEASES_PAGE}" target="_blank" rel="noopener">GitHub Releases ↗</a> 获取离线固件包。</div>`;
  }
}

// ---- Tab 7: CLI & Kernel Logs ----

function appendCli(text) {
  const out = $('cli-output');
  if (!out) return;
  out.textContent += (out.textContent ? '\n' : '') + text;
  out.scrollTop = out.scrollHeight;
}

async function runCliCommand(cmd) {
  const c = String(cmd || '').trim();
  if (!c) return;
  if (!client.connected) {
    toast('请先连接 WebUSB EPM 设备');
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

// ---- Community Submission & Status Lookup Modal ----

const SUBMISSIONS_STORAGE_KEY = 'arkepass_web_submissions';
const SUBMISSIONS_MAX_RECENT = 8;
const THEME_MAX_UNCOMPRESSED_BYTES = 7 * 1024 * 1024;
const THEME_MAX_FILES = 32;

function getSubmissionHubConfig() {
  const cfg = state.hubConfig && state.hubConfig.submissions && typeof state.hubConfig.submissions === 'object'
    ? state.hubConfig.submissions
    : null;
  if (!cfg) {
    return {
      known: false,
      enabled: false,
      maxOperatorMB: 35,
      maxThemeMB: 10,
      requirePasscode: false,
      turnstileSiteKey: '',
    };
  }
  return {
    known: true,
    enabled: Boolean(cfg.enabled),
    maxOperatorMB: Number(cfg.max_operator_mb) || 35,
    maxThemeMB: Number(cfg.max_theme_mb) || 10,
    requirePasscode: Boolean(cfg.require_passcode),
    turnstileSiteKey: String(cfg.turnstile_site_key || '').trim(),
  };
}

function resolveSubmissionsApiBase() {
  const hubBase = resolveActiveHubBase();
  return `${hubBase}/api/v1/submissions`;
}

function loadRecentSubmissions() {
  try {
    if (typeof localStorage === 'undefined') return [];
    const raw = localStorage.getItem(SUBMISSIONS_STORAGE_KEY);
    if (!raw) return [];
    const arr = JSON.parse(raw);
    return Array.isArray(arr) ? arr.slice(0, SUBMISSIONS_MAX_RECENT) : [];
  } catch {
    return [];
  }
}

function saveRecentSubmission(entry) {
  if (!entry || !entry.id) return;
  const list = loadRecentSubmissions().filter((item) => item && item.id !== entry.id);
  list.unshift({
    id: String(entry.id),
    kind: String(entry.kind || 'operators'),
    name: String(entry.name || entry.item_id || entry.id),
    created_at: String(entry.created_at || new Date().toISOString()),
  });
  const trimmed = list.slice(0, SUBMISSIONS_MAX_RECENT);
  try {
    if (typeof localStorage !== 'undefined') {
      localStorage.setItem(SUBMISSIONS_STORAGE_KEY, JSON.stringify(trimmed));
    }
  } catch {
    // ignore storage quota errors
  }
  renderRecentSubmissionsList();
}

function renderRecentSubmissionsList() {
  const box = $('sub-recent-list');
  if (!box) return;
  const list = loadRecentSubmissions();
  if (!list.length) {
    box.innerHTML = '<span class="card-sub">暂无本地投稿回执记录</span>';
    return;
  }
  box.innerHTML = '';
  for (const item of list) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'sm sub-recent-chip';
    btn.dataset.subRecentId = item.id;
    const tag = item.kind === 'themes' ? '主题' : '干员';
    btn.textContent = `${tag} · ${item.name} (${item.id})`;
    box.appendChild(btn);
  }
}

function loadTurnstileScriptOnce() {
  if (typeof window === 'undefined' || typeof document === 'undefined') {
    return Promise.resolve(null);
  }
  if (window.turnstile) return Promise.resolve(window.turnstile);
  if (state.subModal.turnstileScriptLoading) return state.subModal.turnstileScriptLoading;
  state.subModal.turnstileScriptLoading = new Promise((resolve, reject) => {
    const script = document.createElement('script');
    script.src = 'https://challenges.cloudflare.com/turnstile/v0/api.js?render=explicit';
    script.async = true;
    script.defer = true;
    script.onload = () => resolve(window.turnstile || null);
    script.onerror = () => {
      state.subModal.turnstileScriptLoading = null;
      reject(new Error('无法加载 Cloudflare Turnstile 验证脚本'));
    };
    document.head.appendChild(script);
  });
  return state.subModal.turnstileScriptLoading;
}

async function ensureSubmissionTurnstileRendered(forceRerender = false) {
  const scfg = getSubmissionHubConfig();
  const field = $('sub-turnstile-field');
  const box = $('sub-turnstile-box');
  if (!field || !box) return;

  if (!scfg.enabled || !scfg.turnstileSiteKey) {
    field.style.display = 'none';
    state.subModal.turnstileToken = '';
    return;
  }
  field.style.display = 'flex';
  try {
    const ts = await loadTurnstileScriptOnce();
    if (!ts || typeof ts.render !== 'function') return;
    if (state.subModal.turnstileWidgetId !== null) {
      if (!forceRerender) return;
      try { ts.remove(state.subModal.turnstileWidgetId); } catch { /* ignore */ }
      state.subModal.turnstileWidgetId = null;
    }
    box.innerHTML = '';
    state.subModal.turnstileToken = '';
    state.subModal.turnstileWidgetId = ts.render(box, {
      sitekey: scfg.turnstileSiteKey,
      theme: state.webTheme === 'prts' ? 'dark' : 'light',
      callback: (tok) => { state.subModal.turnstileToken = String(tok || ''); },
      'expired-callback': () => { state.subModal.turnstileToken = ''; },
      'error-callback': () => { state.subModal.turnstileToken = ''; },
    });
  } catch (err) {
    box.innerHTML = `<span class="card-sub">${escapeHtml(err.message)}</span>`;
  }
}

function updateSubmissionModalUI() {
  const sm = state.subModal;
  const scfg = getSubmissionHubConfig();

  document.querySelectorAll('#sub-mode-seg button').forEach((b) => {
    const active = b.dataset.subMode === sm.mode;
    b.classList.toggle('active', active);
    b.setAttribute('aria-selected', active ? 'true' : 'false');
  });
  if ($('sub-pane-form')) $('sub-pane-form').style.display = sm.mode === 'form' ? 'flex' : 'none';
  if ($('sub-pane-status')) $('sub-pane-status').style.display = sm.mode === 'status' ? 'flex' : 'none';
  if ($('sub-modal-ftr')) $('sub-modal-ftr').style.display = sm.mode === 'form' ? 'flex' : 'none';

  document.querySelectorAll('#sub-kind-seg button').forEach((b) => {
    b.classList.toggle('active', b.dataset.subKind === sm.kind);
  });

  const isTheme = sm.kind === 'themes';
  const maxMB = isTheme ? scfg.maxThemeMB : scfg.maxOperatorMB;
  if ($('sub-limit-badge')) {
    $('sub-limit-badge').textContent = isTheme ? `上限 ${maxMB} MB · 解压 ≤ 7 MiB` : `上限 ${maxMB} MB`;
  }
  if ($('sub-kind-hint')) {
    $('sub-kind-hint').innerHTML = isTheme
      ? '主题包需包含合法 <code>theme.json</code> 或 <code>epconfig.json</code>，仅允许 1~32 个扁平安全文件名（&lt;40 字符无子目录），解压总大小 ≤ 7 MiB。'
      : '干员包需包含 <code>epconfig.json</code>（根目录或单层子目录），若含 HEVC 视频审核通过后将由 B 机自动转码为 F1C200s 8-bit H.264。';
  }
  if ($('sub-dropzone-title') && !sm.file && !sm.fileBlob) {
    $('sub-dropzone-title').textContent = isTheme
      ? '点击选择或拖入主题外观压缩包 (.zip)'
      : '点击选择或拖入干员素材压缩包 (.zip)';
  }
  if ($('sub-faction-field')) {
    $('sub-faction-field').style.display = isTheme ? 'none' : 'flex';
  }
  if ($('sub-item-id')) {
    $('sub-item-id').placeholder = isTheme
      ? '1~23 位小写字母/数字/下划线/连字符（留空自动生成）'
      : '1~64 位字母/数字/点/下划线/连字符（留空自动生成）';
  }

  const showPasscode = scfg.enabled && scfg.requirePasscode;
  const showTurnstile = scfg.enabled && Boolean(scfg.turnstileSiteKey);
  if ($('sub-security-section')) {
    $('sub-security-section').style.display = (showPasscode || showTurnstile) ? 'flex' : 'none';
  }
  if ($('sub-passcode-field')) {
    $('sub-passcode-field').style.display = showPasscode ? 'flex' : 'none';
  }
  if ($('sub-turnstile-field')) {
    $('sub-turnstile-field').style.display = showTurnstile ? 'flex' : 'none';
  }

  const disabledBanner = $('sub-disabled-banner');
  const disabledMsg = $('sub-disabled-msg');
  if (disabledBanner) {
    if (!scfg.known) {
      disabledBanner.style.display = 'flex';
      if (disabledMsg) {
        disabledMsg.textContent = '当前未能连接官方自建镜像（ep.ikarosr.top），在线投稿与进度查询暂不可用。您仍可通过 GitHub PR 提交作品。';
      }
    } else if (!scfg.enabled) {
      disabledBanner.style.display = 'flex';
      if (disabledMsg) {
        disabledMsg.textContent = '管理员当前已暂停社区在线投稿通道，已提交的作品仍可切至「查询进度」查看状态。';
      }
    } else {
      disabledBanner.style.display = 'none';
    }
  }

  const submitBtn = $('btn-sub-submit');
  if (submitBtn) {
    submitBtn.disabled = sm.uploading || !scfg.enabled || !(sm.fileBlob || sm.file) || !sm.precheckOk;
    submitBtn.textContent = sm.uploading ? '正在上传…' : '提交投稿';
  }
  if ($('btn-submit-close')) {
    $('btn-submit-close').disabled = sm.uploading;
  }
  if ($('btn-sub-cancel')) {
    $('btn-sub-cancel').disabled = sm.uploading;
  }
  if (sm.open && sm.mode === 'form') {
    void ensureSubmissionTurnstileRendered(false);
  }
}

function clearSubmissionPreview() {
  if (state.subModal.previewObjectUrl) {
    try { URL.revokeObjectURL(state.subModal.previewObjectUrl); } catch { /* ignore */ }
    state.subModal.previewObjectUrl = null;
  }
  state.subModal.previewBlob = null;
  state.subModal.previewName = '';
  if ($('sub-preview-input')) $('sub-preview-input').value = '';
  if ($('sub-preview-thumb')) {
    $('sub-preview-thumb').removeAttribute('src');
    $('sub-preview-thumb').style.display = 'none';
  }
  if ($('sub-preview-ph')) $('sub-preview-ph').style.display = '';
  if ($('sub-preview-name')) {
    $('sub-preview-name').textContent = '未选择自定义封面（留空自动取包内 preview）';
  }
  if ($('btn-sub-preview-clear')) $('btn-sub-preview-clear').style.display = 'none';
}

async function handleSubmissionPreviewSelected(file) {
  if (!file) {
    clearSubmissionPreview();
    return;
  }
  if (file.size > 5 * 1024 * 1024) {
    toast('封面图大小超过 5 MB 上限，请重新选择');
    clearSubmissionPreview();
    return;
  }
  try {
    const ab = await file.arrayBuffer();
    const mime = file.type || 'image/png';
    const blob = new Blob([ab], { type: mime });
    if (state.subModal.previewObjectUrl) {
      try { URL.revokeObjectURL(state.subModal.previewObjectUrl); } catch { /* ignore */ }
      state.subModal.previewObjectUrl = null;
    }
    state.subModal.previewBlob = blob;
    state.subModal.previewName = file.name || 'preview.png';
    const url = URL.createObjectURL(blob);
    state.subModal.previewObjectUrl = url;
    if ($('sub-preview-thumb')) {
      $('sub-preview-thumb').src = url;
      $('sub-preview-thumb').style.display = 'block';
    }
    if ($('sub-preview-ph')) $('sub-preview-ph').style.display = 'none';
    if ($('sub-preview-name')) {
      $('sub-preview-name').textContent = `${file.name} (${fmtSize(file.size)})`;
    }
    if ($('btn-sub-preview-clear')) $('btn-sub-preview-clear').style.display = '';
  } catch (err) {
    toast(`读取封面图失败: ${err && err.message ? err.message : '无法读取文件'}`);
    clearSubmissionPreview();
  }
}

function resetSubmissionFileSelection() {
  state.subModal.file = null;
  state.subModal.fileBlob = null;
  state.subModal.fileName = '';
  state.subModal.precheckOk = false;
  if ($('sub-file-input')) $('sub-file-input').value = '';
  if ($('sub-dropzone-sub')) $('sub-dropzone-sub').textContent = '自动在浏览器内预检目录结构、配置文件与 MP4 编码';
  if ($('sub-precheck-box')) $('sub-precheck-box').style.display = 'none';
  if ($('sub-error-box')) $('sub-error-box').style.display = 'none';
  if ($('sub-receipt-box')) $('sub-receipt-box').style.display = 'none';
  updateSubmissionModalUI();
}

function setSubmissionPrecheck(badgeText, badgeCls, msgText, ok) {
  state.subModal.precheckOk = Boolean(ok);
  const box = $('sub-precheck-box');
  const badge = $('sub-precheck-badge');
  const msg = $('sub-precheck-msg');
  if (box) box.style.display = 'flex';
  if (badge) {
    badge.textContent = badgeText;
    badge.className = `badge ${badgeCls || ''}`.trim();
  }
  if (msg) msg.textContent = msgText;
  updateSubmissionModalUI();
}

async function handleSubmissionZipSelected(file) {
  if (!file) return;
  if ($('sub-error-box')) $('sub-error-box').style.display = 'none';
  if ($('sub-receipt-box')) $('sub-receipt-box').style.display = 'none';

  const scfg = getSubmissionHubConfig();
  const isTheme = state.subModal.kind === 'themes';
  const maxMB = isTheme ? scfg.maxThemeMB : scfg.maxOperatorMB;
  const maxBytes = maxMB * 1024 * 1024;

  state.subModal.file = file;
  state.subModal.fileBlob = null;
  state.subModal.fileName = file.name || 'submission.zip';
  if ($('sub-dropzone-title')) $('sub-dropzone-title').textContent = `${file.name} (${fmtSize(file.size)})`;
  if ($('sub-dropzone-sub')) $('sub-dropzone-sub').textContent = '正在浏览器内预检压缩包结构与编码…';

  if (file.size <= 0) {
    setSubmissionPrecheck('压缩包为空', 'danger', '所选文件大小为 0，请重新选择有效的 .zip 压缩包。', false);
    return;
  }
  if (file.size > maxBytes) {
    setSubmissionPrecheck('体积超限', 'danger', `文件大小 ${fmtSize(file.size)} 超过上限 ${maxMB} MB。`, false);
    return;
  }

  try {
    const ab = await file.arrayBuffer();
    const rawFiles = await extractZipRawEntries(ab);
    if (!rawFiles.length) {
      throw new Error('压缩包内没有任何有效文件');
    }
    state.subModal.fileBlob = new Blob([ab], { type: 'application/zip' });
    state.subModal.fileName = file.name || 'submission.zip';

    const topDirs = new Set(rawFiles.filter((f) => f.rel.includes('/')).map((f) => f.rel.split('/')[0]));
    const hasRootFile = rawFiles.some((f) => !f.rel.includes('/'));
    const stripPrefix = (!hasRootFile && topDirs.size === 1) ? `${[...topDirs][0]}/` : '';
    const files = rawFiles
      .map((f) => ({
        rel: stripPrefix && f.rel.startsWith(stripPrefix) ? f.rel.slice(stripPrefix.length) : f.rel,
        data: f.data,
      }))
      .filter((f) => f.rel);

    const decoder = new TextDecoder();
    if (!isTheme) {
      const cfgEntry = files.find((f) => f.rel.toLowerCase() === 'epconfig.json');
      if (!cfgEntry) {
        throw new Error('未在根目录或单层子目录中找到 epconfig.json');
      }
      let cfgObj = null;
      try {
        cfgObj = JSON.parse(decoder.decode(cfgEntry.data).replace(/^\uFEFF/, ''));
      } catch {
        throw new Error('epconfig.json 格式非法，无法解析为 JSON');
      }
      if (cfgObj && typeof cfgObj === 'object') {
        const autoName = String(cfgObj.name || (cfgObj.overlay && cfgObj.overlay.options && cfgObj.overlay.options.operator_name) || '').trim();
        const autoCode = String((cfgObj.overlay && cfgObj.overlay.options && cfgObj.overlay.options.operator_code) || '').trim();
        if ($('sub-name') && !$('sub-name').value.trim() && autoName) {
          $('sub-name').value = autoName;
        }
        if ($('sub-item-id') && !$('sub-item-id').value.trim() && cfgObj.uuid) {
          const clean = cleanDirToken(cfgObj.uuid);
          if (/^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/.test(clean)) {
            $('sub-item-id').value = clean;
          }
        }
        if ($('sub-desc') && !$('sub-desc').value.trim() && autoCode) {
          $('sub-desc').value = autoCode;
        }
      }

      const mp4Files = files.filter((f) => /\.mp4$/i.test(f.rel));
      const badList = [];
      for (const vf of mp4Files) {
        const info = inspectOperatorMp4Bytes(vf.data);
        if (!info.compatible) badList.push(`${vf.rel} (${(info.codec || info.fourcc || 'unknown').toUpperCase()})`);
      }

      if ($('sub-dropzone-sub')) {
        $('sub-dropzone-sub').textContent = `预检通过：共 ${files.length} 个文件，含 ${mp4Files.length} 个 MP4 视频`;
      }
      if (badList.length > 0) {
        setSubmissionPrecheck(
          '检测到 HEVC — B 机自动转码',
          'warn',
          `检测到不兼容编码（${badList.join('、')}）— 审核通过后由 B 机自动转码为 H.264，可直接投稿。`,
          true
        );
      } else {
        setSubmissionPrecheck(
          'H.264 原生兼容',
          'ok',
          mp4Files.length > 0
            ? `已通过目录与 MP4 编码体检（${mp4Files.length} 个 H.264 8-bit 视频），可直接投稿。`
            : '已通过 epconfig.json 结构预检，可直接投稿。',
          true
        );
      }
    } else {
      if (files.length > THEME_MAX_FILES) {
        throw new Error(`主题包文件数量 ${files.length} 超出上限（最多 ${THEME_MAX_FILES} 个）`);
      }
      let totalUncomp = 0;
      let hasMeta = false;
      let autoName = '';
      for (const f of files) {
        if (f.rel.includes('/') || f.rel.length >= 40 || f.rel.includes(':') || f.rel.includes('..')) {
          throw new Error(`主题包仅允许扁平安全文件名（<40 字符无子目录）: ${f.rel}`);
        }
        totalUncomp += f.data.length;
        if (totalUncomp > THEME_MAX_UNCOMPRESSED_BYTES) {
          throw new Error(`主题包解压总大小 ${fmtSize(totalUncomp)} 超出 7 MiB 限制`);
        }
        const low = f.rel.toLowerCase();
        if (low === 'theme.json' || low === 'epconfig.json') {
          let doc = null;
          try {
            doc = JSON.parse(decoder.decode(f.data).replace(/^\uFEFF/, ''));
          } catch {
            throw new Error(`${f.rel} 不是合法 JSON`);
          }
          hasMeta = true;
          if (!autoName && doc && typeof doc.name === 'string') {
            autoName = doc.name.trim();
          }
        }
      }
      if (!hasMeta) {
        throw new Error('主题包必须包含合法的 theme.json 或 epconfig.json');
      }
      if ($('sub-name') && !$('sub-name').value.trim() && autoName) {
        $('sub-name').value = autoName;
      }
      if ($('sub-dropzone-sub')) {
        $('sub-dropzone-sub').textContent = `预检通过：共 ${files.length} 个扁平文件，解压约 ${fmtSize(totalUncomp)}`;
      }
      setSubmissionPrecheck(
        '主题包体检通过',
        'ok',
        `符合 TPK1 扁平规范（${files.length}/${THEME_MAX_FILES} 文件，${fmtSize(totalUncomp)} / 7 MiB），可直接投稿。`,
        true
      );
    }
  } catch (err) {
    state.subModal.fileBlob = null;
    state.subModal.fileName = '';
    if ($('sub-dropzone-sub')) $('sub-dropzone-sub').textContent = '压缩包预检未通过，请修正后重新选择';
    setSubmissionPrecheck('预检未通过', 'danger', err.message || '压缩包校验失败', false);
  }
}

function showSubmissionError(msg) {
  const el = $('sub-error-box');
  if (!el) return;
  el.className = 'op-modal-result err';
  el.textContent = msg;
  el.style.display = 'block';
}

function uploadSubmissionWithProgress(url, formData, onProgress) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open('POST', url, true);
    xhr.upload.addEventListener('progress', (ev) => {
      if (ev.lengthComputable && onProgress) {
        onProgress(Math.round((ev.loaded / Math.max(1, ev.total)) * 100), ev.loaded, ev.total);
      }
    });
    xhr.addEventListener('load', () => {
      let data = null;
      try {
        data = JSON.parse(xhr.responseText || '{}');
      } catch {
        data = null;
      }
      if (xhr.status >= 200 && xhr.status < 300) {
        resolve(data || { ok: true });
      } else {
        const msg = (data && data.error) || xhr.responseText || `HTTP ${xhr.status}`;
        reject(new Error(String(msg).trim()));
      }
    });
    xhr.addEventListener('error', () => reject(new Error('网络错误，无法连接投稿服务器')));
    xhr.addEventListener('abort', () => reject(new Error('上传已取消')));
    xhr.send(formData);
  });
}

async function handleSubmissionFormSubmit(ev) {
  if (ev) ev.preventDefault();
  const sm = state.subModal;
  if (sm.uploading) return;
  if ($('sub-error-box')) $('sub-error-box').style.display = 'none';
  if ($('sub-receipt-box')) $('sub-receipt-box').style.display = 'none';

  const scfg = getSubmissionHubConfig();
  if (!scfg.enabled) {
    showSubmissionError('当前社区投稿通道不可用或已关闭。');
    return;
  }
  const uploadZip = sm.fileBlob || sm.file;
  const uploadZipName = sm.fileName || (sm.file && sm.file.name) || 'submission.zip';
  if (!uploadZip || !sm.precheckOk) {
    showSubmissionError('请先选择并通过预检的 .zip 压缩包。');
    return;
  }
  const name = ($('sub-name') ? $('sub-name').value : '').trim();
  const author = ($('sub-author') ? $('sub-author').value : '').trim();
  if (!name) {
    showSubmissionError('请填写作品名称。');
    if ($('sub-name')) $('sub-name').focus();
    return;
  }
  if (!author) {
    showSubmissionError('请填写作者昵称。');
    if ($('sub-author')) $('sub-author').focus();
    return;
  }
  const itemId = ($('sub-item-id') ? $('sub-item-id').value : '').trim();
  if (itemId) {
    const idRe = sm.kind === 'themes' ? /^[a-z0-9][a-z0-9_-]{0,22}$/ : /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/;
    if (!idRe.test(itemId)) {
      showSubmissionError(sm.kind === 'themes'
        ? '主题 ID 仅允许 1~23 位小写字母、数字、下划线或连字符，且须以小写字母/数字开头。'
        : '干员 ID 仅允许 1~64 位字母、数字、点、下划线或连字符，且须以字母/数字开头。');
      return;
    }
  }
  const passcode = ($('sub-passcode') ? $('sub-passcode').value : '').trim();
  if (scfg.requirePasscode && !passcode) {
    showSubmissionError('请输入投稿口令。');
    if ($('sub-passcode')) $('sub-passcode').focus();
    return;
  }
  if (scfg.turnstileSiteKey && !sm.turnstileToken) {
    showSubmissionError('请先完成人机安全校验。');
    return;
  }

  const fd = new FormData();
  fd.append('kind', sm.kind);
  fd.append('name', name);
  fd.append('author', author);
  if (itemId) fd.append('item_id', itemId);
  if (sm.kind === 'operators' && $('sub-faction') && $('sub-faction').value.trim()) {
    fd.append('faction', $('sub-faction').value.trim());
  }
  if ($('sub-tags') && $('sub-tags').value.trim()) fd.append('tags', $('sub-tags').value.trim());
  if ($('sub-desc') && $('sub-desc').value.trim()) fd.append('desc', $('sub-desc').value.trim());
  if ($('sub-contact') && $('sub-contact').value.trim()) fd.append('contact', $('sub-contact').value.trim());
  if (scfg.requirePasscode) fd.append('passcode', passcode);
  if (scfg.turnstileSiteKey) fd.append('cf_turnstile_response', sm.turnstileToken);
  fd.append('file', uploadZip, uploadZipName);

  if (sm.previewBlob) {
    fd.append('preview', sm.previewBlob, sm.previewName || 'preview.png');
  } else {
    const prevInput = $('sub-preview-input');
    if (prevInput && prevInput.files && prevInput.files[0]) {
      fd.append('preview', prevInput.files[0], prevInput.files[0].name);
    }
  }

  sm.uploading = true;
  updateSubmissionModalUI();
  setProgress('sub', true, 2, '正在上传压缩包至审核队列…');

  try {
    const resp = await uploadSubmissionWithProgress(resolveSubmissionsApiBase(), fd, (pct, loaded, total) => {
      setProgress('sub', true, Math.min(99, pct), `正在上传 (${fmtSize(loaded)} / ${fmtSize(total)})…`);
    });
    setProgress('sub', true, 100, '上传完成，已进入管理员审核队列！');
    const recId = String(resp.id || '');
    if (recId) {
      saveRecentSubmission({ id: recId, kind: resp.kind || sm.kind, name: resp.name || name, created_at: resp.created_at });
      if ($('sub-receipt-id')) $('sub-receipt-id').textContent = recId;
      if ($('sub-receipt-box')) $('sub-receipt-box').style.display = 'flex';
      if ($('sub-query-id')) $('sub-query-id').value = recId;
    }
    toast(`投稿成功！回执编号: ${recId}`);
  } catch (err) {
    setProgress('sub', false);
    showSubmissionError(`投稿失败：${err.message}`);
    if (typeof window !== 'undefined' && window.turnstile && sm.turnstileWidgetId !== null) {
      try {
        window.turnstile.reset(sm.turnstileWidgetId);
        sm.turnstileToken = '';
      } catch { /* ignore */ }
    }
  } finally {
    sm.uploading = false;
    updateSubmissionModalUI();
  }
}

async function querySubmissionStatus(rawId) {
  const id = String(rawId || ($('sub-query-id') ? $('sub-query-id').value : '')).trim();
  const errEl = $('sub-status-err');
  const card = $('sub-status-card');
  if (errEl) errEl.style.display = 'none';
  if (card) card.style.display = 'none';

  if (!id) {
    if (errEl) {
      errEl.className = 'op-modal-result err';
      errEl.textContent = '请输入投稿回执编号（如 sub_...）';
      errEl.style.display = 'block';
    }
    return;
  }
  if ($('sub-query-id')) $('sub-query-id').value = id;

  const btn = $('btn-sub-query');
  if (btn) btn.disabled = true;
  try {
    const resp = await fetchWithTimeout(`${resolveSubmissionsApiBase()}/${encodeURIComponent(id)}`, { cache: 'no-store' }, 8000);
    const data = await resp.json().catch(() => null);
    if (!resp.ok) {
      throw new Error((data && data.error) || `HTTP ${resp.status}`);
    }
    if (!data || !data.id) {
      throw new Error('服务器返回状态格式无效');
    }

    const stMap = {
      pending: { text: '待审核', cls: 'warn' },
      approved: { text: '已通过并上线', cls: 'ok' },
      rejected: { text: '已驳回', cls: 'danger' },
    };
    const stMeta = stMap[data.status] || { text: data.status || '未知', cls: '' };
    const archMap = { none: '未开启/未归档', queued: '归档排队中', archived: '已归档至 GitHub', failed: '归档失败（不影响镜像站使用）' };

    if ($('sub-st-name')) $('sub-st-name').textContent = data.name || data.item_id || data.id;
    if ($('sub-st-badge')) {
      $('sub-st-badge').textContent = stMeta.text;
      $('sub-st-badge').className = `badge ${stMeta.cls}`.trim();
    }
    if ($('sub-st-id')) $('sub-st-id').textContent = data.id;
    if ($('sub-st-kind-item')) $('sub-st-kind-item').textContent = `${data.kind === 'themes' ? '主题包' : '干员素材'} · ${data.item_id || '—'}`;
    if ($('sub-st-author')) $('sub-st-author').textContent = data.author || '匿名';
    if ($('sub-st-transcode')) {
      $('sub-st-transcode').textContent = data.kind === 'themes'
        ? '不适用（主题包）'
        : (data.transcoded_h264 ? '已由 B 机转码为 8-bit H.264' : '原生兼容 / 未转码');
    }
    if ($('sub-st-archive')) {
      $('sub-st-archive').textContent = archMap[data.github_archive_status] || data.github_archive_status || '—';
    }
    if ($('sub-st-time')) {
      const cAt = data.created_at ? new Date(data.created_at).toLocaleString() : '—';
      const rAt = data.reviewed_at ? new Date(data.reviewed_at).toLocaleString() : '未审核';
      $('sub-st-time').textContent = `${cAt} / ${rAt}`;
    }
    if ($('sub-st-note')) {
      $('sub-st-note').textContent = `审核备注：${data.review_note || '暂无'}`;
    }
    if (card) card.style.display = 'flex';
  } catch (err) {
    if (errEl) {
      errEl.className = 'op-modal-result err';
      errEl.textContent = `查询失败：${err.message}`;
      errEl.style.display = 'block';
    }
  } finally {
    if (btn) btn.disabled = false;
  }
}

function setMobileMoreOpen(open) {
  const on = Boolean(open);
  if ($('mobile-more-sheet')) $('mobile-more-sheet').classList.toggle('open', on);
  if ($('mobile-more-backdrop')) $('mobile-more-backdrop').classList.toggle('open', on);
  if ($('btn-mob-more')) {
    $('btn-mob-more').classList.toggle('active', on);
    $('btn-mob-more').setAttribute('aria-expanded', on ? 'true' : 'false');
  }
}

async function openSubmissionModal({ mode = 'form', kind = 'operators' } = {}) {
  setMobileMoreOpen(false);
  state.subModal.open = true;
  state.subModal.mode = mode === 'status' ? 'status' : 'form';
  const prevKind = state.subModal.kind;
  state.subModal.kind = kind === 'themes' ? 'themes' : 'operators';
  if (prevKind !== state.subModal.kind) {
    resetSubmissionFileSelection();
  }
  if ($('submit-modal')) $('submit-modal').classList.add('open');
  renderRecentSubmissionsList();
  if (!state.hubConfig) {
    await discoverSameOriginHub();
  }
  updateSubmissionModalUI();
}

function closeSubmissionModal() {
  if (state.subModal.uploading) return;
  state.subModal.open = false;
  if ($('submit-modal')) $('submit-modal').classList.remove('open');
  resetSubmissionFileSelection();
  clearSubmissionPreview();
}

// ---- DOM Bootstrap ----

export function bindBackdropClickClose(el, onClose) {
  if (!el || typeof onClose !== 'function') return;
  let startedOnBackdrop = false;
  el.addEventListener('pointerdown', (e) => {
    startedOnBackdrop = (e.target === el);
  });
  el.addEventListener('click', (e) => {
    const shouldClose = startedOnBackdrop && e.target === el;
    startedOnBackdrop = false;
    if (shouldClose) onClose();
  });
}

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
    $('btn-fel-connect').disabled = true;
  } else {
    navigator.usb.addEventListener('disconnect', (ev) => {
      if (client.device && ev.device === client.device) disconnectDevice();
      if (felClient.device && ev.device === felClient.device) {
        felClient.disconnect();
        state.felInfo = null;
        updateFelUI();
      }
    });
  }

  applyWebTheme(state.webTheme);
  renderThemesTab();
  renderFelThemePicker();

  if ($('btn-web-theme')) {
    $('btn-web-theme').addEventListener('click', () => {
      applyWebTheme(state.webTheme === 'prts' ? 'rhine' : 'prts');
    });
  }
  if ($('btn-replay-intro')) {
    $('btn-replay-intro').addEventListener('click', () => playBootIntro(true));
  }
  if ($('btn-splash-skip')) {
    $('btn-splash-skip').addEventListener('click', () => dismissBootIntro());
  }
  if ($('chk-splash-disable')) {
    $('chk-splash-disable').addEventListener('change', (e) => {
      if (typeof localStorage !== 'undefined') {
        localStorage.setItem('arkepass_web_skip_intro', e.target.checked ? '1' : '0');
      }
    });
  }
  playBootIntro(false);

  const switchTab = (target) => {
    if (!target || !$(`tab-${target}`)) return;
    state.activeTab = target;
    document.querySelectorAll('.tab-btn').forEach((b) => b.classList.toggle('active', b.dataset.tab === target));
    document.querySelectorAll('[data-mob-tab]').forEach((b) => b.classList.toggle('active', b.dataset.mobTab === target));
    document.querySelectorAll('.panel').forEach((p) => p.classList.toggle('active', p.id === `tab-${target}`));
    const meta = TAB_META[target];
    if (meta) {
      if ($('topbar-code')) $('topbar-code').textContent = meta.code;
      if ($('topbar-title')) $('topbar-title').textContent = meta.title;
    }
    setMobileMoreOpen(false);
    if (target === 'apps') {
      if (state.appsCatalog.length === 0) loadCloudApps();
      if (client.connected) scanInstalledAppsOnDevice();
    }
    if (target === 'operators') {
      if (state.opsCatalog.length === 0) loadCloudOperators();
      if (client.connected) loadLocalOperators();
    }
    if (target === 'themes' && client.connected) queryDeviceTheme();
    if (target === 'wifi' && client.connected) refreshWifiAndBambuStatus();
    if (target === 'files' && client.connected) loadFileManagerDir(state.fmPath);
    if (target === 'flash') {
      if (!state.themesStoreLoaded) loadCloudThemes(false);
      if ($('ota-cloud-box') && $('ota-cloud-box').textContent.includes('点击')) loadCloudLatestRelease();
    }
  };

  // About / Community Modal
  const openAboutModal = () => {
    setMobileMoreOpen(false);
    if ($('about-modal')) $('about-modal').classList.add('open');
  };
  const closeAboutModal = () => {
    if ($('about-modal')) $('about-modal').classList.remove('open');
  };
  if ($('btn-open-about')) $('btn-open-about').addEventListener('click', openAboutModal);
  if ($('btn-mob-about')) $('btn-mob-about').addEventListener('click', openAboutModal);
  if ($('btn-about-close')) $('btn-about-close').addEventListener('click', closeAboutModal);
  bindBackdropClickClose($('about-modal'), () => closeAboutModal());
  if ($('about-qr-img')) {
    $('about-qr-img').addEventListener('error', () => {
      if ($('about-qr-wrap')) $('about-qr-wrap').style.display = 'none';
    });
  }

  // Client High-Speed Downloads Modal
  const openClientDownloadsModal = () => {
    setMobileMoreOpen(false);
    closeAboutModal();
    if ($('client-downloads-modal')) $('client-downloads-modal').classList.add('open');
    void loadClientDownloadsModal(false);
  };
  const closeClientDownloadsModal = () => {
    if ($('client-downloads-modal')) $('client-downloads-modal').classList.remove('open');
  };
  document.querySelectorAll('[data-open-downloads]').forEach((btn) => {
    btn.addEventListener('click', openClientDownloadsModal);
  });
  if ($('btn-dl-close')) $('btn-dl-close').addEventListener('click', closeClientDownloadsModal);
  if ($('btn-dl-refresh')) $('btn-dl-refresh').addEventListener('click', () => {
    void loadClientDownloadsModal(true);
  });
  bindBackdropClickClose($('client-downloads-modal'), () => closeClientDownloadsModal());

  // Community Submission & Status Lookup Modal
  if ($('btn-open-submit')) $('btn-open-submit').addEventListener('click', () => openSubmissionModal({ mode: 'form', kind: 'operators' }));
  if ($('btn-mob-submit')) $('btn-mob-submit').addEventListener('click', () => openSubmissionModal({ mode: 'form', kind: 'operators' }));
  if ($('btn-submit-operator')) $('btn-submit-operator').addEventListener('click', () => openSubmissionModal({ mode: 'form', kind: 'operators' }));
  if ($('btn-submit-theme')) $('btn-submit-theme').addEventListener('click', () => openSubmissionModal({ mode: 'form', kind: 'themes' }));
  if ($('btn-submit-close')) $('btn-submit-close').addEventListener('click', () => closeSubmissionModal());
  if ($('btn-sub-cancel')) $('btn-sub-cancel').addEventListener('click', () => closeSubmissionModal());
  if ($('btn-sub-preview-pick') && $('sub-preview-input')) {
    $('btn-sub-preview-pick').addEventListener('click', () => $('sub-preview-input').click());
    $('sub-preview-input').addEventListener('change', (e) => {
      const f = e.target.files && e.target.files[0];
      void handleSubmissionPreviewSelected(f || null);
    });
  }
  if ($('btn-sub-preview-clear')) {
    $('btn-sub-preview-clear').addEventListener('click', () => clearSubmissionPreview());
  }
  bindBackdropClickClose($('submit-modal'), () => {
    if (!state.subModal.uploading) closeSubmissionModal();
  });
  document.querySelectorAll('#sub-mode-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      if (state.subModal.uploading) return;
      state.subModal.mode = b.dataset.subMode === 'status' ? 'status' : 'form';
      updateSubmissionModalUI();
      if (state.subModal.mode === 'status') renderRecentSubmissionsList();
    });
  });
  document.querySelectorAll('#sub-kind-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      if (state.subModal.uploading) return;
      const nextKind = b.dataset.subKind === 'themes' ? 'themes' : 'operators';
      if (nextKind !== state.subModal.kind) {
        state.subModal.kind = nextKind;
        resetSubmissionFileSelection();
      }
      updateSubmissionModalUI();
    });
  });
  if ($('sub-dropzone') && $('sub-file-input')) {
    bindDropzone($('sub-dropzone'), $('sub-file-input'), (file) => {
      void handleSubmissionZipSelected(file);
    });
  }
  if ($('sub-pane-form')) {
    $('sub-pane-form').addEventListener('submit', (e) => {
      void handleSubmissionFormSubmit(e);
    });
  }
  if ($('btn-sub-copy-id')) {
    $('btn-sub-copy-id').addEventListener('click', async () => {
      const id = ($('sub-receipt-id') ? $('sub-receipt-id').textContent : '').trim();
      if (!id || id === '—') return;
      try {
        await navigator.clipboard.writeText(id);
        toast(`已复制回执编号: ${id}`);
      } catch {
        toast(`请手动复制回执编号: ${id}`);
      }
    });
  }
  if ($('btn-sub-goto-status')) {
    $('btn-sub-goto-status').addEventListener('click', () => {
      const id = ($('sub-receipt-id') ? $('sub-receipt-id').textContent : '').trim();
      state.subModal.mode = 'status';
      updateSubmissionModalUI();
      renderRecentSubmissionsList();
      if (id && id !== '—') void querySubmissionStatus(id);
    });
  }
  if ($('btn-sub-query')) {
    $('btn-sub-query').addEventListener('click', () => {
      void querySubmissionStatus();
    });
  }
  if ($('sub-query-id')) {
    $('sub-query-id').addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        void querySubmissionStatus();
      }
    });
  }
  if ($('sub-recent-list')) {
    $('sub-recent-list').addEventListener('click', (e) => {
      const chip = e.target.closest('[data-sub-recent-id]');
      if (chip) void querySubmissionStatus(chip.dataset.subRecentId);
    });
  }

  // Operator Transfer Modal controls (locked while running)
  if ($('btn-op-modal-close')) {
    $('btn-op-modal-close').addEventListener('click', () => closeOpTransferModal());
  }
  if ($('btn-op-modal-cancel-warn')) {
    $('btn-op-modal-cancel-warn').addEventListener('click', () => {
      if (state.opModal.pendingDecision) state.opModal.pendingDecision(false);
    });
  }
  if ($('btn-op-modal-force')) {
    $('btn-op-modal-force').addEventListener('click', () => {
      if (state.opModal.pendingDecision) state.opModal.pendingDecision(true);
    });
  }
  bindBackdropClickClose($('op-transfer-modal'), () => {
    if (!state.opModal.running) closeOpTransferModal();
  });
  if (typeof document !== 'undefined') {
    document.addEventListener('keydown', (e) => {
      if (e.key !== 'Escape') return;
      if ($('submit-modal') && $('submit-modal').classList.contains('open')) {
        if (state.subModal.uploading) {
          e.preventDefault();
          return;
        }
        closeSubmissionModal();
        return;
      }
      if ($('mobile-more-sheet') && $('mobile-more-sheet').classList.contains('open')) {
        setMobileMoreOpen(false);
        return;
      }
      if ($('client-downloads-modal') && $('client-downloads-modal').classList.contains('open')) {
        closeClientDownloadsModal();
        return;
      }
      if ($('about-modal') && $('about-modal').classList.contains('open')) {
        closeAboutModal();
        return;
      }
      if (state.opModal.open) {
        if (state.opModal.running) {
          e.preventDefault();
          return;
        }
        closeOpTransferModal();
      }
    });
  }

  document.querySelectorAll('.tab-btn').forEach((btn) => {
    btn.addEventListener('click', () => switchTab(btn.dataset.tab));
  });
  document.querySelectorAll('[data-mob-tab]').forEach((btn) => {
    btn.addEventListener('click', () => switchTab(btn.dataset.mobTab));
  });
  if ($('btn-mob-more')) {
    $('btn-mob-more').addEventListener('click', () => {
      const isOpen = $('mobile-more-sheet') && $('mobile-more-sheet').classList.contains('open');
      setMobileMoreOpen(!isOpen);
    });
  }
  if ($('btn-mob-more-close')) {
    $('btn-mob-more-close').addEventListener('click', () => setMobileMoreOpen(false));
  }
  if ($('mobile-more-backdrop')) {
    $('mobile-more-backdrop').addEventListener('click', () => setMobileMoreOpen(false));
  }
  if ($('btn-mob-sync-time')) {
    $('btn-mob-sync-time').addEventListener('click', () => {
      setMobileMoreOpen(false);
      syncDeviceTime(true);
    });
  }
  if ($('btn-mob-replay-intro')) {
    $('btn-mob-replay-intro').addEventListener('click', () => {
      setMobileMoreOpen(false);
      playBootIntro(true);
    });
  }
  if ($('link-mob-wiki')) {
    $('link-mob-wiki').addEventListener('click', () => setMobileMoreOpen(false));
  }
  if ($('btn-top-fel')) {
    $('btn-top-fel').addEventListener('click', () => {
      switchTab('flash');
      if (!felClient.connected) connectFelDevice();
    });
  }

  // Topbar
  $('btn-connect').addEventListener('click', () => connectDevice(false));
  $('link-connect-any').addEventListener('click', (e) => {
    e.preventDefault();
    connectDevice(true);
  });
  $('btn-disconnect').addEventListener('click', () => disconnectDevice());
  $('btn-sync-time').addEventListener('click', () => syncDeviceTime(true));
  if ($('btn-ov-sync-time')) $('btn-ov-sync-time').addEventListener('click', () => syncDeviceTime(true));
  $('btn-refresh-overview').addEventListener('click', () => refreshDeviceOverview());
  $('btn-snap').addEventListener('click', () => captureScreenshot(false));
  if ($('btn-snap-save')) {
    $('btn-snap-save').addEventListener('click', () => savePreviewPng());
  }

  // Tab 04: Official & Custom Themes
  if ($('btn-theme-refresh')) $('btn-theme-refresh').addEventListener('click', () => loadCloudThemes(true));
  if ($('btn-theme-query')) $('btn-theme-query').addEventListener('click', () => queryDeviceTheme());
  if ($('btn-theme-push-all')) $('btn-theme-push-all').addEventListener('click', () => pushThemePacksToDevice('all', false));
  if ($('btn-theme-import-zip') && $('theme-zip-input')) {
    $('btn-theme-import-zip').addEventListener('click', () => $('theme-zip-input').click());
    $('theme-zip-input').addEventListener('change', async () => {
      const f = $('theme-zip-input').files?.[0];
      $('theme-zip-input').value = '';
      if (f) await importCustomThemeZip(f);
    });
  }
  if ($('themes-grid')) {
    $('themes-grid').addEventListener('click', (e) => {
      const appBtn = e.target.closest('[data-theme-apply]');
      if (appBtn && !appBtn.disabled) {
        applyDeviceTheme(appBtn.dataset.themeApply);
        return;
      }
      const pushBtn = e.target.closest('[data-theme-push]');
      if (pushBtn && !pushBtn.disabled) {
        pushThemePacksToDevice(pushBtn.dataset.themePush, true);
      }
    });
  }

  // Tab 1: Remote & Quick Controls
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

  $('rng-brightness').addEventListener('input', (e) => {
    $('lbl-brightness').textContent = `${e.target.value} / 9`;
  });
  $('btn-apply-brightness').addEventListener('click', async () => {
    if (!client.connected) return;
    const lv = Math.max(1, Math.min(9, Number($('rng-brightness').value) || 6));
    const pwm = Math.max(20, Math.round((lv * 255) / 9));
    try {
      await client.execCommand(`syscfg set brightness ${lv}`, 4000);
      await client.execCommand(`bl ${pwm}`, 4000).catch(() => {});
      await client.execCommand('syscfg save', 4000);
      toast(`背光亮度已设为 ${lv} / 9 并保存`);
    } catch (err) {
      toast(`亮度设置失败: ${err.message}`);
    }
  });
  $('btn-switch-usb').addEventListener('click', async () => {
    if (!client.connected) return;
    const mode = $('sel-usb-mode').value;
    if (mode !== 'epm' && !confirm(`切换到 USB 模式「${mode}」后，设备将重新枚举 USB，当前 WebUSB 会话将断开，确定继续吗？`)) {
      return;
    }
    try {
      const res = await client.execCommand(`usb mode ${mode}`, 5000);
      toast(res.stdout ? res.stdout.trim() : `已切换至 USB ${mode}`);
    } catch (err) {
      toast(`切换失败: ${err.message}`);
    }
  });

  // Tab 2: Apps
  $('btn-apps-refresh').addEventListener('click', () => loadCloudApps());
  $('btn-apps-list-dev').addEventListener('click', async () => {
    await scanInstalledAppsOnDevice();
    toast(`已刷新设备应用列表（共 ${state.deviceAppSlugs.size} 个）`);
  });
  $('btn-app-stop').addEventListener('click', async () => {
    if (!client.connected) return;
    try {
      const res = await client.execCommand('app stop', 5000);
      toast((res.stdout || '已发送停止前台应用指令').trim());
    } catch (err) {
      toast(`停止失败: ${err.message}`);
    }
  });
  $('btn-dbg-install').addEventListener('click', () => installDebugLocalEpapp());
  document.querySelectorAll('#apps-target-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      state.appsTarget = b.dataset.target;
      document.querySelectorAll('#apps-target-seg button').forEach((x) => x.classList.toggle('active', x === b));
      renderAppsGrid();
    });
  });
  $('apps-grid').addEventListener('click', async (e) => {
    const swSD = e.target.closest('[data-app-switch-sd]');
    if (swSD) {
      state.appsTarget = 'sd';
      document.querySelectorAll('#apps-target-seg button').forEach((x) => {
        x.classList.toggle('active', x.dataset.target === 'sd');
      });
      renderAppsGrid();
      toast('已切换应用安装目标为 TF 卡 (0:/)');
      return;
    }
    const toggleBtn = e.target.closest('[data-app-packs-toggle]');
    if (toggleBtn) {
      const slug = toggleBtn.dataset.appPacksToggle;
      state.appPacksOpen[slug] = !state.appPacksOpen[slug];
      renderAppsGrid();
      return;
    }
    const optBtn = e.target.closest('[data-app-packs-opt]');
    if (optBtn) {
      const slug = optBtn.dataset.appPacksOpt;
      const selAll = optBtn.dataset.sel === '1';
      const app = state.appsCatalog.find((a) => a.slug === slug);
      if (app && Array.isArray(app.data_packs)) {
        const s = ensureAppPackSelection(app);
        for (const p of app.data_packs) {
          if (p.required) s.add(p.id);
          else if (selAll) s.add(p.id);
          else s.delete(p.id);
        }
        renderAppsGrid();
      }
      return;
    }
    const runBtn = e.target.closest('[data-app-run]');
    if (runBtn) {
      try {
        const res = await client.execCommand(`app run ${runBtn.dataset.appRun}`, 6000);
        toast((res.stdout || `已启动 ${runBtn.dataset.appRun}`).trim());
      } catch (err) {
        toast(`启动失败: ${err.message}`);
      }
      return;
    }
    const inst = e.target.closest('[data-app-install]');
    if (inst) installCloudApp(inst.dataset.appInstall);
    const uninst = e.target.closest('[data-app-uninstall]');
    if (uninst) uninstallCloudApp(uninst.dataset.appUninstall);
  });
  $('apps-grid').addEventListener('change', (e) => {
    const chk = e.target.closest('[data-app-pack-chk]');
    if (!chk) return;
    const slug = chk.dataset.appPackChk;
    const packId = chk.dataset.packId;
    const app = state.appsCatalog.find((a) => a.slug === slug);
    if (!app || !Array.isArray(app.data_packs)) return;
    const pack = app.data_packs.find((p) => p.id === packId);
    if (!pack || pack.required) {
      chk.checked = true;
      return;
    }
    const s = ensureAppPackSelection(app);
    if (chk.checked) s.add(packId);
    else s.delete(packId);
    renderAppsGrid();
  });

  // Tab 3: Operators
  $('btn-local-ops-refresh').addEventListener('click', () => loadLocalOperators());
  $('btn-prts-reload').addEventListener('click', async () => {
    if (!client.connected) return;
    try {
      const res = await client.execCommand('prts reload', 8000);
      toast((res.stdout || '已热刷新干员目录').trim());
      await loadLocalOperators();
    } catch (err) {
      toast(`热刷新失败: ${err.message}`);
    }
  });
  $('local-ops-list').addEventListener('click', async (e) => {
    const playBtn = e.target.closest('[data-local-op-play]');
    if (playBtn) {
      try {
        const res = await client.execCommand(`prts op ${playBtn.dataset.localOpPlay}`, 5000);
        toast((res.stdout || `已切换干员 #${playBtn.dataset.localOpPlay}`).trim());
        await loadLocalOperators();
      } catch (err) {
        toast(`切换失败: ${err.message}`);
      }
      return;
    }
    const delBtn = e.target.closest('[data-local-op-del]');
    if (delBtn) {
      const target = delBtn.dataset.localOpDel;
      if (!confirm(`确定递归删除干员目录「${target}」并释放空间吗？`)) return;
      try {
        await deletePathRecursive(target, true);
        await client.execCommand('prts reload', 8000).catch(() => {});
        toast(`已删除 ${target}`);
        await Promise.allSettled([loadLocalOperators(), refreshDeviceOverview()]);
      } catch (err) {
        toast(`删除失败: ${err.message}`);
      }
    }
  });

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

  // Tab 4: Wi-Fi
  $('btn-wifi-status').addEventListener('click', () => refreshWifiAndBambuStatus());
  $('btn-wifi-scan').addEventListener('click', () => scanWifiAPs());
  $('btn-wifi-connect').addEventListener('click', async () => {
    if (!client.connected) return;
    const ssid = ($('wifi-ssid').value || '').trim();
    const pass = $('wifi-pass').value || '';
    if (!ssid) {
      toast('请先输入或点选 Wi-Fi SSID');
      return;
    }
    try {
      toast(`正在保存并连接「${ssid}」…`);
      const qSsid = quoteCliArg(ssid);
      const qPass = quoteCliArg(pass);
      const saveCmd = pass ? `wifi save ${qSsid} ${qPass}` : `wifi save ${qSsid}`;
      const joinCmd = pass ? `wifi join ${qSsid} ${qPass}` : `wifi join ${qSsid}`;
      await client.execCommand(saveCmd, 6000);
      const joinRes = await client.execCommand(joinCmd, 20000);
      toast((joinRes.stdout || '连接命令已执行').trim().slice(0, 90));
      await refreshWifiAndBambuStatus();
    } catch (err) {
      toast(`Wi-Fi 连接失败: ${err.message}`);
    }
  });
  $('btn-wifi-disconnect').addEventListener('click', async () => {
    if (!client.connected) return;
    await client.execCommand('wifi disconnect', 6000).catch(() => {});
    toast('已断开 Wi-Fi');
    await refreshWifiAndBambuStatus();
  });
  $('btn-wifi-clear').addEventListener('click', async () => {
    if (!client.connected || !confirm('确定清除设备上保存的 Wi-Fi 配置吗？')) return;
    await client.execCommand('wifi clear', 6000).catch(() => {});
    toast('已清除 Wi-Fi 配置');
    await refreshWifiAndBambuStatus();
  });

  // Tab 5: File Manager
  document.querySelectorAll('#fm-drive-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      state.fmDrive = b.dataset.drive;
      state.fmPath = `${state.fmDrive}/`;
      if (client.connected) loadFileManagerDir(state.fmPath);
    });
  });
  document.querySelectorAll('[data-fm-jump]').forEach((b) => {
    b.addEventListener('click', () => {
      if (!client.connected) return;
      const sub = b.dataset.fmJump;
      loadFileManagerDir(sub ? `${state.fmDrive}/${sub}` : `${state.fmDrive}/`);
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
      const dispPath = delBtn.dataset.fmDel;
      const isDir = delBtn.dataset.fmIsdir === '1';
      if (isProtectedEpmPath(dispPath)) {
        toast('受保护系统文件禁止删除');
        return;
      }
      const msg = isDir ? `确定递归删除文件夹「${dispPath}」及其全部子文件吗？` : `确定删除文件「${dispPath}」吗？`;
      if (!confirm(msg)) return;
      try {
        await deletePathRecursive(dispPath, isDir);
        toast(`已删除 ${dispPath}`);
        await loadFileManagerDir(state.fmPath);
      } catch (err) {
        toast(`删除失败: ${err.message}`);
      }
    }
  });

  // Tab 6: Flash (OTA + FEL)
  bindDropzone($('ota-dropzone'), $('ota-file-input'), handleSelectedFirmwareFile);
  document.querySelectorAll('#fw-variant-seg button').forEach((b) => {
    b.addEventListener('click', () => {
      const v = b.dataset.fwVariant === 'lite' ? 'lite' : 'standard';
      state.fwVariant = v;
      updateFwVariantUI();
      if (v === 'lite' && $('fel-board-rev') && $('fel-screen-type')) {
        $('fel-board-rev').value = '4';
        $('fel-screen-type').value = '6';
      }
    });
  });
  updateFwVariantUI();
  if ($('fel-board-rev')) {
    $('fel-board-rev').addEventListener('change', (e) => {
      if (Number(e.target.value) === 4 && $('fel-screen-type')) {
        $('fel-screen-type').value = '6';
      }
    });
  }
  if ($('fw-release-select')) {
    $('fw-release-select').addEventListener('change', (e) => {
      state.selectedReleaseTag = e.target.value || '';
    });
  }
  if ($('btn-fetch-latest-fw')) {
    $('btn-fetch-latest-fw').addEventListener('click', () => fetchLatestFirmware(state.fwVariant));
  }
  $('btn-ota-start').addEventListener('click', () => runOTAFlow());
  $('btn-ota-reboot').addEventListener('click', async () => {
    if (!client.connected) return;
    await client.execCommand('reboot', 5000).catch(() => {});
    toast('已发送重启指令，请等待设备重新启动');
  });
  $('btn-ota-check-cloud').addEventListener('click', () => loadCloudLatestRelease());

  $('btn-fel-connect').addEventListener('click', () => connectFelDevice());
  $('btn-fel-disconnect').addEventListener('click', async () => {
    await felClient.disconnect();
    state.felInfo = null;
    updateFelUI();
    toast('已断开 FEL 设备');
  });
  $('btn-fel-reset').addEventListener('click', async () => {
    if (!felClient.connected) return;
    try {
      await felClient.resetDevice();
      await felClient.disconnect();
      state.felInfo = null;
      updateFelUI();
      toast('已发送 FEL 看门狗软件复位指令');
    } catch (err) {
      toast(`FEL 复位失败: ${err.message}`);
    }
  });
  $('btn-fel-flash').addEventListener('click', () => runFelFlashFlow());
  if ($('btn-fel-import-theme') && $('fel-theme-zip-input')) {
    $('btn-fel-import-theme').addEventListener('click', () => $('fel-theme-zip-input').click());
    $('fel-theme-zip-input').addEventListener('change', (e) => {
      const f = e.target.files && e.target.files[0];
      e.target.value = '';
      if (f) stageCustomThemeZipForFel(f);
    });
  }

  $('fel-preconfig').addEventListener('change', (e) => {
    $('fel-preconfig-fields').style.opacity = e.target.checked ? '1' : '0.45';
  });

  // Tab 7: CLI
  document.querySelectorAll('[data-cli]').forEach((b) => {
    b.addEventListener('click', () => runCliCommand(b.dataset.cli));
  });
  $('btn-cli-clear').addEventListener('click', () => {
    $('cli-output').textContent = '';
  });
  $('btn-cli-export').addEventListener('click', () => {
    const txt = $('cli-output').textContent || '';
    const blob = new Blob([txt], { type: 'text/plain;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `arkepass-cli-${new Date().toISOString().replace(/[:.]/g, '-')}.txt`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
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
  discoverSameOriginHub().finally(() => {
    loadHubReleases();
    loadCloudApps();
    loadCloudThemes(false);
  });
}

if (typeof document !== 'undefined') {
  document.addEventListener('DOMContentLoaded', init);
}
