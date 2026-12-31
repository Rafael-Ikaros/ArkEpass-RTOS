<script setup lang="ts">
import { computed, onMounted, ref } from 'vue';
import {
  apiGet,
  apiPost,
  apiUpload,
  fmtSize,
  type AppStateResponse,
  type ThemeListResponse,
  type ThemePackStatus,
} from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
}>();

const loading = ref(false);
const refreshingStore = ref(false);
const busyId = ref('');
const themes = ref<ThemePackStatus[]>([]);
const deviceThemeId = ref('');
const packsReady = ref(false);
const storeLoaded = ref(false);
const zipInput = ref<HTMLInputElement | null>(null);

const OFFICIAL_IDS = new Set(['rhine', 'prts', 'endfield', 'starrail', 'zzz', 'genshin', 'eva']);
const officialList = computed(() => themes.value.filter((t) => !t.is_custom && OFFICIAL_IDS.has(t.id)));
const communityList = computed(() => themes.value.filter((t) => !t.is_custom && !OFFICIAL_IDS.has(t.id)));
const customList = computed(() => themes.value.filter((t) => t.is_custom));

async function loadThemes() {
  loading.value = true;
  try {
    const res = await apiGet<ThemeListResponse>('/api/themes/list');
    themes.value = res.themes || [];
    deviceThemeId.value = res.device_theme_id || '';
    packsReady.value = Boolean(res.packs_ready);
    storeLoaded.value = Boolean(res.store_loaded);
  } catch (err) {
    emit('toast', `加载主题列表失败: ${(err as Error).message}`);
  } finally {
    loading.value = false;
  }
}

async function refreshCloudStore(silent = false) {
  refreshingStore.value = true;
  try {
    const res = await apiPost<{ message?: string; themes?: ThemePackStatus[]; packs_ready?: boolean; store_loaded?: boolean }>('/api/themes/refresh', {});
    if (Array.isArray(res.themes)) {
      themes.value = res.themes;
    }
    if (typeof res.packs_ready === 'boolean') {
      packsReady.value = res.packs_ready;
    }
    storeLoaded.value = true;
    if (!silent) {
      emit('toast', res.message || '云端主题库已刷新');
    }
  } catch (err) {
    if (!silent) {
      emit('toast', `刷新云端主题库失败: ${(err as Error).message}`);
    }
  } finally {
    refreshingStore.value = false;
  }
}

async function applyTheme(themeId: string) {
  busyId.value = `apply-${themeId}`;
  try {
    const res = await apiPost<{ message?: string; id?: string }>('/api/themes/apply', { theme_id: themeId });
    deviceThemeId.value = res.id || themeId;
    emit('toast', res.message || `已切换主题：${themeId}`);
  } catch (err) {
    emit('toast', `切换失败: ${(err as Error).message}`);
  } finally {
    busyId.value = '';
  }
}

async function downloadTheme(themeId: string) {
  busyId.value = `dl-${themeId}`;
  try {
    const res = await apiPost<{ message?: string }>('/api/themes/download', { theme_id: themeId });
    emit('toast', res.message || `已在线缓存主题 ${themeId}`);
    await loadThemes();
  } catch (err) {
    emit('toast', `在线下载失败: ${(err as Error).message}`);
  } finally {
    busyId.value = '';
  }
}

async function installTheme(themeId: string, apply: boolean) {
  busyId.value = `inst-${themeId}`;
  try {
    const res = await apiPost<{ message?: string; applied_theme_id?: string }>('/api/themes/install', {
      theme_id: themeId,
      apply,
    });
    if (res.applied_theme_id) {
      deviceThemeId.value = res.applied_theme_id;
    }
    emit('toast', res.message || '主题包推送完成');
    await loadThemes();
    emit('refresh');
  } catch (err) {
    emit('toast', `推送失败: ${(err as Error).message}`);
  } finally {
    busyId.value = '';
  }
}

async function onImportZip(ev: Event) {
  const inp = ev.target as HTMLInputElement;
  const f = inp.files?.[0];
  inp.value = '';
  if (!f) return;
  busyId.value = 'import-zip';
  const fd = new FormData();
  fd.append('file', f);
  if (props.state?.epm?.connected) {
    fd.append('apply', 'true');
  } else {
    fd.append('select_for_flash', 'true');
  }
  try {
    const res = await apiUpload<{ message?: string; theme?: { id?: string }; applied?: boolean }>('/api/themes/import', fd);
    if (res.applied && res.theme?.id) {
      deviceThemeId.value = res.theme.id;
    }
    emit('toast', res.message || `已导入自定义主题 ${f.name}`);
    await loadThemes();
    emit('refresh');
  } catch (err) {
    emit('toast', `导入主题包失败: ${(err as Error).message}`);
  } finally {
    busyId.value = '';
  }
}

async function deleteCustom(themeId: string) {
  if (!window.confirm(`确定删除本地已导入的自定义主题「${themeId}」缓存吗？`)) return;
  busyId.value = `del-${themeId}`;
  try {
    const res = await apiPost<{ message?: string }>('/api/themes/delete', { theme_id: themeId });
    emit('toast', res.message || `已删除 ${themeId}`);
    await loadThemes();
    emit('refresh');
  } catch (err) {
    emit('toast', `删除失败: ${(err as Error).message}`);
  } finally {
    busyId.value = '';
  }
}

onMounted(async () => {
  await loadThemes();
  if (!storeLoaded.value) {
    void refreshCloudStore(true);
  }
});
</script>

<template>
  <div class="card card-accent">
    <div class="card-hdr">
      <div class="card-title">
        主题包管理（内置 PRTS + 云端主题库 + 自定义 .zip）
        <span class="badge" :class="packsReady ? 'ok' : 'info'">{{ packsReady ? '6 套官方包均已缓存' : (storeLoaded ? 'store-themes 已同步' : '支持在线按需下载') }}</span>
        <span v-if="deviceThemeId" class="badge info">设备当前：{{ deviceThemeId }}</span>
      </div>
      <div class="row">
        <button type="button" class="sm" :disabled="refreshingStore" @click="refreshCloudStore(false)">
          {{ refreshingStore ? '同步中…' : '刷新云端主题库' }}
        </button>
        <button type="button" class="sm" :disabled="loading" @click="loadThemes">刷新本地</button>
        <button type="button" class="sm" :disabled="busyId !== ''" @click="zipInput?.click()">
          {{ busyId === 'import-zip' ? '导入中…' : '导入自定义主题包 (.zip)' }}
        </button>
        <input ref="zipInput" type="file" accept=".zip" style="display:none" @change="onImportZip" />
        <button
          type="button"
          class="sm primary"
          :disabled="!props.state?.epm?.connected || busyId !== ''"
          @click="installTheme('all', false)"
        >
          {{ busyId === 'inst-all' ? '下载并推送中…' : '推送全部 6 套官方主题包' }}
        </button>
      </div>
    </div>

    <div class="muted">
      固件仅内置默认 <code>PRTS</code> 主题；其他官方与自定义主题均按需在线下载或导入 <code>.zip</code> 后推送到 <code>1:/themes/&lt;id&gt;/</code>（也支持在「固件刷机」页随 FEL 8 秒极速写入）。
    </div>

    <div class="t-grid">
      <div
        v-for="t in officialList"
        :key="t.id"
        class="t-card"
        :class="{ active: deviceThemeId === t.id }"
      >
        <div class="row spread">
          <div class="row">
            <span class="t-swatch" :style="{ background: t.accent, color: t.is_dark ? '#0A0D13' : '#FFFFFF' }">
              {{ t.is_builtin ? '默认' : `0${t.index}` }}
            </span>
            <div>
              <div style="font-weight:700">{{ t.name }}</div>
              <div class="muted mono" style="font-size:11px">{{ t.id }} · 彩蛋：{{ t.easter_egg }}</div>
            </div>
          </div>
          <span class="badge" :class="t.ready ? 'ok' : (t.is_builtin ? 'info' : 'warn')">
            {{ t.ready ? fmtSize(t.total_bytes) : (t.is_builtin ? '固件内置' : '未缓存 · 可在线下载') }}
          </span>
        </div>

        <div class="row">
          <button
            v-if="!t.ready && t.downloadable"
            type="button"
            class="sm"
            :disabled="busyId !== ''"
            @click="downloadTheme(t.id)"
          >
            {{ busyId === `dl-${t.id}` ? '下载中…' : '在线下载' }}
          </button>
          <button
            type="button"
            class="sm"
            :disabled="!props.state?.epm?.connected || busyId !== ''"
            @click="applyTheme(t.id)"
          >
            {{ busyId === `apply-${t.id}` ? '切换中…' : '即刻切换' }}
          </button>
          <button
            type="button"
            class="sm primary"
            :disabled="!props.state?.epm?.connected || busyId !== ''"
            @click="installTheme(t.id, true)"
          >
            {{ busyId === `inst-${t.id}` ? '拉取并推送…' : (t.ready ? '推送并应用' : '下载并推送') }}
          </button>
        </div>
      </div>
    </div>
  </div>

  <!-- Community / Cloud Store Themes (from store-themes branch) -->
  <div v-if="communityList.length" class="card">
    <div class="card-hdr">
      <div class="card-title">
        云端社区主题库（{{ communityList.length }}）
        <span class="badge info">来源：store-themes</span>
      </div>
    </div>
    <div class="t-grid">
      <div
        v-for="t in communityList"
        :key="t.id"
        class="t-card"
        :class="{ active: deviceThemeId === t.id }"
      >
        <div class="row spread">
          <div class="row">
            <span class="t-swatch" :style="{ background: t.accent || '#23ADE5', color: t.is_dark ? '#0A0D13' : '#FFFFFF' }">云端</span>
            <div>
              <div style="font-weight:700">{{ t.name }}</div>
              <div class="muted mono" style="font-size:11px">
                {{ t.id }}<template v-if="t.author"> · {{ t.author }}</template><template v-if="t.version"> · v{{ t.version }}</template>
              </div>
            </div>
          </div>
          <span class="badge" :class="t.ready ? 'ok' : 'warn'">
            {{ t.ready ? fmtSize(t.total_bytes) : (t.total_bytes ? `云端 ${fmtSize(t.total_bytes)}` : '可在线下载') }}
          </span>
        </div>
        <div v-if="t.description" class="muted" style="font-size:12px">{{ t.description }}</div>

        <div class="row">
          <button
            v-if="!t.ready && t.downloadable"
            type="button"
            class="sm"
            :disabled="busyId !== ''"
            @click="downloadTheme(t.id)"
          >
            {{ busyId === `dl-${t.id}` ? '下载中…' : '在线下载' }}
          </button>
          <button
            type="button"
            class="sm"
            :disabled="!props.state?.epm?.connected || busyId !== ''"
            @click="applyTheme(t.id)"
          >
            {{ busyId === `apply-${t.id}` ? '切换中…' : '即刻切换' }}
          </button>
          <button
            type="button"
            class="sm primary"
            :disabled="!props.state?.epm?.connected || busyId !== ''"
            @click="installTheme(t.id, true)"
          >
            {{ busyId === `inst-${t.id}` ? '拉取并推送…' : (t.ready ? '推送并应用' : '下载并推送') }}
          </button>
        </div>
      </div>
    </div>
  </div>

  <!-- Imported Custom Themes -->
  <div v-if="customList.length" class="card">
    <div class="card-hdr">
      <div class="card-title">
        已导入自定义主题包（{{ customList.length }}）
        <span class="badge ok">可用于 EPM 推送与 FEL 烧录</span>
      </div>
    </div>
    <div class="t-grid">
      <div
        v-for="t in customList"
        :key="t.id"
        class="t-card"
        :class="{ active: deviceThemeId === t.id }"
      >
        <div class="row spread">
          <div class="row">
            <span class="t-swatch" :style="{ background: t.accent || '#23ADE5', color: t.is_dark ? '#0A0D13' : '#FFFFFF' }">ZIP</span>
            <div>
              <div style="font-weight:700">{{ t.name }}</div>
              <div class="muted mono" style="font-size:11px">{{ t.id }} · {{ t.file_count }} 文件</div>
            </div>
          </div>
          <span class="badge ok">{{ fmtSize(t.total_bytes) }}</span>
        </div>

        <div class="row">
          <button
            type="button"
            class="sm"
            :disabled="!props.state?.epm?.connected || busyId !== ''"
            @click="applyTheme(t.id)"
          >
            {{ busyId === `apply-${t.id}` ? '切换中…' : '即刻切换' }}
          </button>
          <button
            type="button"
            class="sm primary"
            :disabled="!props.state?.epm?.connected || busyId !== ''"
            @click="installTheme(t.id, true)"
          >
            {{ busyId === `inst-${t.id}` ? '推送中…' : '推送并应用' }}
          </button>
          <button
            type="button"
            class="sm danger"
            :disabled="busyId !== ''"
            @click="deleteCustom(t.id)"
          >
            删除
          </button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.t-grid {
  display: grid;
  grid-template-columns: repeat(auto-fill, minmax(250px, 1fr));
  gap: 10px;
}
.t-card {
  background: var(--surface-sub);
  border: 1px solid var(--border);
  padding: 12px;
  display: flex;
  flex-direction: column;
  gap: 10px;
}
.t-card.active {
  border-color: var(--accent);
  box-shadow: inset 3px 0 0 var(--accent);
}
.t-swatch {
  width: 30px;
  height: 30px;
  display: flex;
  align-items: center;
  justify-content: center;
  font-family: var(--mono);
  font-size: 11px;
  font-weight: 700;
}
</style>
