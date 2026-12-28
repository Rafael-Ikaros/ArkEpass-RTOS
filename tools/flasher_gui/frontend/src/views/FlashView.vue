<script setup lang="ts">
import { ref } from 'vue';
import { apiPost, apiUpload, OFFICIAL_THEMES, type AppStateResponse } from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
}>();

const fwInput = ref<HTMLInputElement | null>(null);
const sdBusy = ref(false);

async function updateFlashConfig(patch: Record<string, unknown>) {
  try {
    await apiPost('/api/flash/config', patch);
    emit('refresh');
  } catch (err) {
    emit('toast', `保存刷机配置失败: ${(err as Error).message}`);
  }
}

async function selectVariant(id: string) {
  try {
    const res = await apiPost<{ message?: string }>('/api/fw/select-variant', { id });
    emit('toast', res.message || `已切换固件版本: ${id}`);
    emit('refresh');
  } catch (err) {
    emit('toast', `切换固件失败: ${(err as Error).message}`);
  }
}

async function downloadStandardOnline() {
  try {
    await apiPost('/api/update/check');
    const res = await apiPost<{ message?: string }>('/api/update/download-fw', { variant: 'standard', kind: 'epu' });
    emit('toast', res.message || '开始在线拉取最新标准版固件…');
    emit('refresh');
  } catch (err) {
    emit('toast', `在线拉取失败: ${(err as Error).message}`);
  }
}

async function onUploadFw(ev: Event) {
  const inp = ev.target as HTMLInputElement;
  const f = inp.files?.[0];
  inp.value = '';
  if (!f) return;
  const fd = new FormData();
  fd.append('file', f);
  try {
    const res = await apiUpload<{ message?: string }>('/api/upload/fw', fd);
    emit('toast', res.message || `已加载固件 ${f.name}`);
    emit('refresh');
  } catch (err) {
    emit('toast', `加载固件失败: ${(err as Error).message}`);
  }
}

async function pickLocalFw() {
  try {
    const res = await apiPost<{ message?: string }>('/api/flash/pick-fw');
    if (res.message) emit('toast', res.message);
    emit('refresh');
  } catch {
    fwInput.value?.click();
  }
}

async function startFelFlash() {
  if (!window.confirm('确定开始 FEL 极速线刷写入 SPI-NAND 吗？')) return;
  try {
    const res = await apiPost<{ message?: string }>('/api/flash/start');
    emit('toast', res.message || '已启动 FEL 线刷');
    emit('refresh');
  } catch (err) {
    emit('toast', `启动刷机失败: ${(err as Error).message}`);
  }
}

async function startOTA() {
  if (!window.confirm('确定通过 EPM 免拆机 A/B OTA 升级非活动槽位吗？')) return;
  try {
    const res = await apiPost<{ message?: string }>('/api/ota/upgrade', { auto_reboot: true });
    emit('toast', res.message || '已开始 A/B OTA 升级');
    emit('refresh');
  } catch (err) {
    emit('toast', `OTA 失败: ${(err as Error).message}`);
  }
}

async function refreshSD() {
  sdBusy.value = true;
  try {
    await apiPost('/api/sd/refresh');
    emit('refresh');
  } finally {
    sdBusy.value = false;
  }
}

async function writeSD() {
  if (!window.confirm('警告：写卡将覆盖选中可移动磁盘的全部数据，确定继续吗？')) return;
  try {
    const res = await apiPost<{ message?: string }>('/api/sd/write');
    emit('toast', res.message || '已开始写入 TF 卡镜像');
    emit('refresh');
  } catch (err) {
    emit('toast', `写卡失败: ${(err as Error).message}`);
  }
}
</script>

<template>
  <!-- Step 1: Firmware Source -->
  <div class="card card-accent">
    <div class="card-hdr">
      <div class="card-title">
        STEP 01 // 选择或拉取固件
        <span class="badge" :class="state?.flash?.has_fw ? 'ok' : 'warn'">
          {{ state?.flash?.has_fw ? state.bundle.tag || '固件就绪' : '未加载固件' }}
        </span>
      </div>
      <div class="row">
        <button type="button" class="sm primary" @click="downloadStandardOnline">在线拉取最新标准版</button>
        <button type="button" class="sm" @click="pickLocalFw">选择本地 .epu / .epfw</button>
        <input ref="fwInput" type="file" accept=".epu,.epfw,.zip" style="display:none" @change="onUploadFw" />
      </div>
    </div>

    <div class="muted">{{ state?.flash?.fw_summary || state?.flash?.fw_err || '请选择内置固件变体、在线拉取最新标准版，或导入本地 .epu / .epfw 文件。' }}</div>

    <div v-if="state?.bundle?.variants?.length" class="row">
      <button
        v-for="v in state.bundle.variants"
        :key="v.id"
        type="button"
        class="sm"
        :class="{ primary: state.bundle.active_variant === v.id }"
        @click="selectVariant(v.id)"
      >
        {{ v.label }} ({{ v.version || v.tag }})
      </button>
    </div>
  </div>

  <!-- Step 2: Hardware & 6-Theme Preconfig (Auto swap_br, no deprecated screens) -->
  <div class="card">
    <div class="card-hdr">
      <div class="card-title">STEP 02 // 硬件与 6 主题预配置（写入 RFJ1）</div>
      <label class="row" style="font-size:12.5px;cursor:pointer">
        <input
          type="checkbox"
          :checked="state?.flash?.preconfig"
          @change="updateFlashConfig({ preconfig: ($event.target as HTMLInputElement).checked })"
        />
        <span>烧录时写入出厂预配置</span>
      </label>
    </div>

    <div class="form-grid">
      <div class="field">
        <label>主板版本</label>
        <select
          :value="state?.flash?.board_rev ?? 3"
          @change="updateFlashConfig({ board_rev: Number(($event.target as HTMLSelectElement).value) })"
        >
          <option :value="3">v0.6 (主流手持版)</option>
          <option :value="2">v0.5</option>
          <option :value="1">v0.3</option>
          <option :value="0">v0.2</option>
          <option :value="4">B0.1 (10 寸价签屏)</option>
        </select>
      </div>

      <div class="field">
        <label>屏幕面板（自动匹配通道反色）</label>
        <select
          :value="state?.flash?.screen_type ?? 0"
          @change="updateFlashConfig({ screen_type: Number(($event.target as HTMLSelectElement).value) })"
        >
          <option :value="0">老五屏 (laowu，自动反色)</option>
          <option :value="1">HSD 屏 (hsd)</option>
          <option :value="2">BOE 屏 (boe)</option>
          <option :value="5">HG4274 屏 (hg4274)</option>
          <option :value="6">10 寸 B0.1 屏 (lcd10，自动反色)</option>
        </select>
      </div>

      <div class="field">
        <label>首次开机落点</label>
        <select
          :value="state?.flash?.boot_mode ?? 1"
          @change="updateFlashConfig({ boot_mode: Number(($event.target as HTMLSelectElement).value) })"
        >
          <option :value="1">直进快速上手 + 9.6s 启动仪式</option>
          <option :value="0">首次硬件选择向导</option>
          <option :value="2">跳过全部向导直进主屏</option>
        </select>
      </div>

      <div class="field">
        <label>烧录策略</label>
        <label class="row" style="min-height:34px;cursor:pointer">
          <input
            type="checkbox"
            :checked="state?.flash?.factory_clean"
            @change="updateFlashConfig({ factory_clean: ($event.target as HTMLInputElement).checked })"
          />
          <span>整片擦除 SPI-NAND</span>
        </label>
      </div>
    </div>

    <div class="field">
      <label>预置开机主题（写入 RFJ1 <code>ui_theme</code> 字节）</label>
      <div class="grid-3">
        <button
          v-for="t in OFFICIAL_THEMES"
          :key="t.id"
          type="button"
          class="theme-pick"
          :class="{ active: (state?.flash?.ui_theme ?? 0) === t.index }"
          @click="updateFlashConfig({ ui_theme: t.index })"
        >
          <span class="swatch" :style="{ background: t.accent }"></span>
          <div>
            <div style="font-size:12.5px;font-weight:700">{{ t.name }}</div>
            <div class="muted mono" style="font-size:10.5px">0{{ t.index }} · {{ t.sub }}</div>
          </div>
        </button>
      </div>
    </div>
  </div>

  <!-- Step 3: Execute Flash / OTA / SD -->
  <div class="grid-2">
    <div class="card">
      <div class="card-hdr">
        <div class="card-title">STEP 03A // FEL 8 秒极速线刷 & A/B OTA</div>
        <span class="badge" :class="state?.fel?.connected ? 'ok' : 'warn'">
          {{ state?.fel?.connected ? state.fel.soc_name : '未连 FEL' }}
        </span>
      </div>
      <div class="muted">{{ state?.fel?.connected ? `SPI-NAND: ${state.fel.nand_info}` : '按住 FEL 键上电进行底层救砖/全新烧录，或连接 EPM 执行免拆机 A/B OTA。' }}</div>
      <div class="row">
        <button type="button" class="success" :disabled="state?.busy || !state?.flash?.has_fw" @click="startFelFlash">一键 FEL 极速线刷</button>
        <button type="button" class="primary" :disabled="state?.busy || !state?.epm?.connected || !state?.flash?.has_fw" @click="startOTA">免拆机 A/B OTA</button>
        <button type="button" class="sm" @click="apiPost('/api/fel/probe').then(() => emit('refresh'))">探测 FEL</button>
      </div>
    </div>

    <div class="card">
      <div class="card-hdr">
        <div class="card-title">STEP 03B // TF 卡冷启动镜像烧录</div>
        <button type="button" class="sm" :disabled="sdBusy" @click="refreshSD">刷新磁盘</button>
      </div>
      <div class="muted">{{ state?.sd?.summary || '请选择可移动 TF 卡并烧录冷启动镜像。' }}</div>
      <div class="row">
        <select
          v-if="state?.sd?.disks?.length"
          :value="state.sd.selected"
          style="flex:1"
          @change="apiPost('/api/sd/select', { index: Number(($event.target as HTMLSelectElement).value) }).then(() => emit('refresh'))"
        >
          <option v-for="(d, idx) in state.sd.disks" :key="d.number" :value="idx">
            Disk {{ d.number }} · {{ d.label }} ({{ d.size_gb }} GB)
          </option>
        </select>
        <button type="button" class="amber" :disabled="state?.busy || !state?.sd?.has_img || !state?.sd?.disks?.length" @click="writeSD">写入 TF 卡</button>
      </div>
    </div>
  </div>
</template>

<style scoped>
.theme-pick {
  justify-content: flex-start;
  text-align: left;
  padding: 8px 10px;
  min-height: 46px;
}
.theme-pick.active {
  border-color: var(--accent);
  background: var(--accent-soft);
  box-shadow: inset 3px 0 0 var(--accent);
}
.swatch {
  width: 14px;
  height: 14px;
  border: 1px solid rgba(0, 0, 0, 0.25);
  flex-shrink: 0;
}
</style>
