// Typed REST API client matching tools/flasher_gui/core/webui_server*.go & theme_packs.go

export interface AppCapabilities {
  platform: string;
  mobile: boolean;
  epm: boolean;
  ota: boolean;
  app_store: boolean;
  operators: boolean;
  wifi: boolean;
  remote: boolean;
  rndis: boolean;
  cli: boolean;
  bambu_cloud: boolean;
  bambu_bridge: boolean;
  fel: boolean;
  adb: boolean;
  sd_writer: boolean;
  batch_flash: boolean;
  cast: boolean;
  pcmon: boolean;
  vdd: boolean;
  tunnel: boolean;
  self_update: boolean;
  file_dialog: boolean;
  file_upload: boolean;
}

export interface EPMDeviceEntry {
  id: string;
  serial: string;
  path: string;
  label: string;
  model?: string;
  active: boolean;
}

export interface EPMFileEntry {
  name: string;
  path: string;
  is_dir: boolean;
  size: number;
  protected: boolean;
  display_name?: string;
  subtitle?: string;
  kind?: string;
  thumb_url?: string;
}

export interface ThemePackStatus {
  id: string;
  index: number;
  name: string;
  accent: string;
  is_dark: boolean;
  easter_egg: string;
  author?: string;
  version?: string;
  description?: string;
  is_custom?: boolean;
  is_builtin?: boolean;
  is_store_theme?: boolean;
  cached?: boolean;
  ready: boolean;
  downloadable?: boolean;
  file_count: number;
  total_bytes: number;
  preview_url?: string;
  source?: string;
}

export interface ThemeListResponse {
  ok?: boolean;
  packs_root: string;
  packs_ready: boolean;
  device_theme: number;
  device_theme_id?: string;
  flash_theme: number;
  flash_theme_id?: string;
  store_loaded?: boolean;
  store_branch?: string;
  themes: ThemePackStatus[];
}

export interface RemoteVariantView {
  id: string;
  label: string;
  desc: string;
  fw_tag: string;
  epu_cached: boolean;
  sd_cached: boolean;
  epu_path?: string;
  sd_path?: string;
}

export interface UpdateSnapshot {
  app_version: string;
  app_commit?: string;
  checking: boolean;
  downloading: boolean;
  download_task: string;
  download_pct: number;
  download_speed_kb: number;
  download_stage: string;
  last_checked: string;
  last_error: string;
  manifest_ready: boolean;
  published_at: string;
  release_url: string;
  toolbox_update_available: boolean;
  toolbox_latest: { version: string; asset: string; size: number; notes: string };
  android_update_available: boolean;
  android_latest: { version: string; asset: string; size: number; notes: string };
  app_update_available: boolean;
  firmware_latest_version: string;
  firmware_notes: string;
  firmware_variants: RemoteVariantView[];
  firmware_update_available: boolean;
  device_firmware: {
    connected: boolean;
    booted_slot: string;
    current_version: string;
    latest_version: string;
    variant: string;
    update_available: boolean;
    status: string;
  };
  config: {
    repo: string;
    mirror_prefix: string;
    auto_check: boolean;
  };
  mirror_presets: Array<{ id: string; label: string; prefix: string }>;
}

export interface AppCatalogItem {
  slug: string;
  name: string;
  desc: string;
  version: string;
  author: string;
  category: string;
  size: number;
  selected: boolean;
  source: string;
  cached: boolean;
  installed_flash: boolean;
  installed_sd: boolean;
  installed_version: string;
  update_status: string;
  storage_hint?: string;
}

export interface AppStateResponse {
  app_version: string;
  platform: string;
  mobile_mode?: boolean;
  capabilities: AppCapabilities;
  busy: boolean;
  is_admin: boolean;
  progress: { pct: number; stage: string };
  bundle: {
    source_name: string;
    tag: string;
    has_fw: boolean;
    has_sd: boolean;
    fw_summary: string;
    sd_summary: string;
    active_variant: string;
    variants: Array<{
      id: string;
      label: string;
      desc: string;
      version: string;
      has_fw: boolean;
      has_sd: boolean;
      tag: string;
    }>;
  };
  epm: {
    connected: boolean;
    device_id: string;
    serial: string;
    selected_id: string;
    devices: EPMDeviceEntry[];
    model: string;
    kernel: string;
    screen: string;
    display: string;
    sd_mounted: boolean;
    nand_total: number;
    nand_free: number;
  };
  ota: {
    available: boolean;
    booted_slot: string;
    active_slot: string;
    confirmed_slot: string;
    trial_pending: boolean;
    slot_a_valid: boolean;
    slot_b_valid: boolean;
    slot_a_tag: string;
    slot_b_tag: string;
  };
  rndis: {
    online: boolean;
    ip: string;
    target_ip: string;
    is_wifi_ip: boolean;
  };
  wifi: {
    busy: boolean;
    status: {
      connected: boolean;
      ssid: string;
      ip: string;
      rssi: number;
      state: string;
    };
    aps: Array<{ ssid: string; rssi: number; channel: number; security: string }>;
    last_err: string;
  };
  flash: {
    has_fw: boolean;
    fw_summary: string;
    fw_err: string;
    factory_clean: boolean;
    turbo_ram: boolean;
    preconfig: boolean;
    board_rev: number;
    screen_type: number;
    swap_br: boolean;
    boot_mode: number;
    ui_theme: number;
    theme_id: string;
  };
  fel?: {
    connected: boolean;
    soc_name: string;
    nand_info: string;
    raw_error: string;
  };
  sd: {
    has_img: boolean;
    summary: string;
    err: string;
    disks: Array<{ number: number; label: string; size_gb: number }>;
    selected: number;
  };
  apps: {
    to_sd: boolean;
    outdated_count: number;
    catalog: AppCatalogItem[];
  };
  bambu: {
    logged_in: boolean;
    uid: string;
    region: string;
    status: string;
    busy: boolean;
    devices: Array<{ dev_id: string; name: string; dev_product_name: string; online: boolean; lan_ip: string }>;
  };
  cast?: { running: boolean; status: string; fps: number; kbps: number };
  pcmon?: { running: boolean; hz: number; sent: number };
  time_sync: { synced_at: string; device: string };
  update?: UpdateSnapshot;
  logs?: Array<{ seq: number; line: string }>;
}

export async function apiGet<T = Record<string, unknown>>(url: string): Promise<T> {
  const res = await fetch(url, { cache: 'no-store' });
  const data = await res.json();
  if (!res.ok && data && typeof data.error === 'string') {
    throw new Error(data.error);
  }
  return data as T;
}

export async function apiPost<T = Record<string, unknown>>(url: string, body?: unknown): Promise<T> {
  const res = await fetch(url, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: body !== undefined ? JSON.stringify(body) : '{}',
  });
  const data = await res.json();
  if (data && typeof data.error === 'string' && data.error) {
    throw new Error(data.error);
  }
  return data as T;
}

export async function apiUpload<T = Record<string, unknown>>(url: string, fd: FormData): Promise<T> {
  const res = await fetch(url, { method: 'POST', body: fd });
  const data = await res.json();
  if (data && typeof data.error === 'string' && data.error) {
    throw new Error(data.error);
  }
  return data as T;
}

export function fmtSize(bytes: number | undefined): string {
  const b = Number(bytes || 0);
  if (b <= 0) return '0 B';
  if (b < 1024) return `${b} B`;
  if (b < 1024 * 1024) return `${(b / 1024).toFixed(1)} KB`;
  if (b < 1024 * 1024 * 1024) return `${(b / (1024 * 1024)).toFixed(2)} MB`;
  return `${(b / (1024 * 1024 * 1024)).toFixed(2)} GB`;
}

export const OFFICIAL_THEMES = [
  { id: 'prts', index: 1, name: '明日方舟 PRTS', sub: '内置默认 · PRTS OS', accent: '#23ADE5', bg: '#0A0D13', egg: '普瑞赛斯', builtin: true },
  { id: 'rhine', index: 0, name: '莱茵生命', sub: '外置包 · RHINE LAB', accent: '#E8722A', bg: '#F3EDE2', egg: '克丽斯腾', builtin: false },
  { id: 'endfield', index: 2, name: '明日方舟：终末地', sub: '外置包 · ENDFIELD', accent: '#E0B800', bg: '#ECEEF1', egg: '佩丽卡', builtin: false },
  { id: 'starrail', index: 3, name: '崩坏：星穹铁道', sub: '外置包 · STAR RAIL', accent: '#E6C775', bg: '#0D1326', egg: '开拓星神', builtin: false },
  { id: 'zzz', index: 4, name: '绝区零', sub: '外置包 · H.D.D.', accent: '#C8F900', bg: '#141518', egg: '挽昼', builtin: false },
  { id: 'genshin', index: 5, name: '原神', sub: '外置包 · TEYVAT', accent: '#B89862', bg: '#F5F3EE', egg: '天理维系者', builtin: false },
  { id: 'eva', index: 6, name: '新世纪福音战士 · NERV', sub: '外置包 · NERV // MAGI', accent: '#FF7A00', bg: '#0A0B0E', egg: '初号机觉醒', builtin: false },
] as const;
