<script setup lang="ts">
import { onMounted, ref } from 'vue';
import { apiGet, apiPost, fmtSize, type AppStateResponse, type ThemeListResponse, type ThemePackStatus } from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
}>();

const loading = ref(false);
const busyId = ref('');
const themes = ref<ThemePackStatus[]>([]);
const deviceTheme = ref(-1);
const packsReady = ref(false);

async function loadThemes() {
  loading.value = true;
  try {
    const res = await apiGet<ThemeListResponse>('/api/themes/list');
    themes.value = res.themes || [];
    deviceTheme.value = typeof res.device_theme === 'number' ? res.device_theme : -1;
    packsReady.value = Boolean(res.packs_ready);
  } catch (err) {
    emit('toast', `加载主题列表失败: ${(err as Error).message}`);
  } finally {
    loading.value = false;
  }
}

async function applyTheme(idx: number) {
  busyId.value = `apply-${idx}`;
  try {
    const res = await apiPost<{ message?: string }>('/api/themes/apply', { theme: idx });
    deviceTheme.value = idx;
    emit('toast', res.message || `已切换主题 #${idx}`);
  } catch (err) {
    emit('toast', `切换失败: ${(err as Error).message}`);
  } finally {
    busyId.value = '';
  }
}

async function installTheme(themeId: string, apply: boolean) {
  busyId.value = `inst-${themeId}`;
  try {
    const res = await apiPost<{ message?: string; applied_theme?: number }>('/api/themes/install', {
      theme_id: themeId,
      apply,
    });
    if (typeof res.applied_theme === 'number' && res.applied_theme >= 0) {
      deviceTheme.value = res.applied_theme;
    }
    emit('toast', res.message || '主题包推送完成');
    emit('refresh');
  } catch (err) {
    emit('toast', `推送失败: ${(err as Error).message}`);
  } finally {
    busyId.value = '';
  }
}

onMounted(loadThemes);
</script>

<template>
  <div class="card card-accent">
    <div class="card-hdr">
      <div class="card-title">
        6 套官方视觉主题包
        <span class="badge" :class="packsReady ? 'ok' : 'warn'">{{ packsReady ? '本地主题包就绪' : '部分主题包缺失' }}</span>
        <span v-if="deviceTheme >= 0" class="badge info">设备当前：#{{ deviceTheme }}</span>
      </div>
      <div class="row">
        <button type="button" class="sm" :disabled="loading" @click="loadThemes">刷新</button>
        <button
          type="button"
          class="sm primary"
          :disabled="!props.state?.epm?.connected || !packsReady || busyId !== ''"
          @click="installTheme('all', false)"
        >
          {{ busyId === 'inst-all' ? '推送中…' : '一键推送全部 6 套主题包' }}
        </button>
      </div>
    </div>

    <div class="muted">
      推送目标为 <code>1:/themes/&lt;id&gt;/</code>（含透明开机图标、1.2s 快启微动画、9.6s 启动仪式、待机循环与高精度彩蛋）。
    </div>

    <div class="t-grid">
      <div
        v-for="t in themes"
        :key="t.id"
        class="t-card"
        :class="{ active: deviceTheme === t.index }"
      >
        <div class="row spread">
          <div class="row">
            <span class="t-swatch" :style="{ background: t.accent, color: t.is_dark ? '#0A0D13' : '#FFFFFF' }">0{{ t.index }}</span>
            <div>
              <div style="font-weight:700">{{ t.name }}</div>
              <div class="muted mono" style="font-size:11px">{{ t.id }} · 彩蛋：{{ t.easter_egg }}</div>
            </div>
          </div>
          <span class="badge" :class="t.ready ? 'ok' : 'warn'">
            {{ t.ready ? fmtSize(t.total_bytes) : `${t.file_count}/8` }}
          </span>
        </div>

        <div class="row">
          <button
            type="button"
            class="sm"
            :disabled="!props.state?.epm?.connected || busyId !== ''"
            @click="applyTheme(t.index)"
          >
            {{ busyId === `apply-${t.index}` ? '切换中…' : '即刻切换' }}
          </button>
          <button
            type="button"
            class="sm primary"
            :disabled="!props.state?.epm?.connected || !t.ready || busyId !== ''"
            @click="installTheme(t.id, true)"
          >
            {{ busyId === `inst-${t.id}` ? '推送中…' : '推送并应用' }}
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
