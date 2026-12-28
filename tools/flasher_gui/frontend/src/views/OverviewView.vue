<script setup lang="ts">
import { computed, ref } from 'vue';
import { apiPost, fmtSize, OFFICIAL_THEMES, type AppStateResponse } from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
  isMobile: boolean;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
  (e: 'navigate', tab: 'overview' | 'assets' | 'operators' | 'apps' | 'themes' | 'files' | 'flash' | 'tools' | 'update'): void;
}>();

const snapUrl = ref('');
const snapBusy = ref(false);
const cmdBusy = ref(false);
const connected = computed(() => Boolean(props.state?.epm?.connected || props.state?.rndis?.online));

async function syncTime() {
  try {
    const res = await apiPost<{ message?: string }>('/api/remote/sync-time');
    emit('toast', res.message || '已同步设备时间');
    emit('refresh');
  } catch (err) {
    emit('toast', `同步时间失败: ${(err as Error).message}`);
  }
}

async function captureScreen() {
  snapBusy.value = true;
  try {
    snapUrl.value = `/api/remote/screenshot?t=${Date.now()}`;
  } finally {
    window.setTimeout(() => { snapBusy.value = false; }, 350);
  }
}

async function sendCmd(cmd: string, confirmMsg?: string) {
  if (confirmMsg && !window.confirm(confirmMsg)) return;
  cmdBusy.value = true;
  try {
    const res = await apiPost<{ output?: string; message?: string }>('/api/remote/cmd', { cmd });
    emit('toast', (res.output || res.message || `已执行: ${cmd}`).trim().slice(0, 80));
    emit('refresh');
  } catch (err) {
    emit('toast', `指令失败: ${(err as Error).message}`);
  } finally {
    cmdBusy.value = false;
  }
}

async function quickTheme(themeId: string) {
  try {
    const res = await apiPost<{ message?: string }>('/api/themes/apply', { theme_id: themeId });
    emit('toast', res.message || `已切换主题：${themeId}`);
  } catch (err) {
    emit('toast', `切换主题失败: ${(err as Error).message}`);
  }
}

async function discoverLan() {
  try {
    const res = await apiPost<{ message?: string; ip?: string }>('/api/device/discover');
    emit('toast', res.message || (res.ip ? `已发现设备 ${res.ip}` : '探测完成'));
    emit('refresh');
  } catch (err) {
    emit('toast', `探测失败: ${(err as Error).message}`);
  }
}
</script>

<template>
  <div class="grid-overview" :class="{ 'is-single': isMobile }">
    <!-- Left: Live Screenshot (Desktop only; hidden in mobile App to save vertical space) -->
    <div v-if="!isMobile" class="card card-accent">
      <div class="card-hdr">
        <div class="card-title">实机画面</div>
        <button type="button" class="sm primary" :disabled="!connected || snapBusy" @click="captureScreen">
          {{ snapBusy ? '截取中…' : '截取画面' }}
        </button>
      </div>
      <div class="snap-box">
        <img v-if="snapUrl" :src="snapUrl" alt="设备画面" @error="snapUrl = ''" />
        <span v-else class="muted" style="padding:12px;text-align:center">连接设备后点击「截取画面」预览实机屏幕</span>
      </div>
    </div>

    <!-- Right / Mobile Full-Width: Metrics, Quick Theme & Remote -->
    <div class="overview-stack">
      <div class="card" :class="{ 'card-accent': isMobile }">
        <div class="card-hdr">
          <div class="card-title">
            {{ isMobile ? '当前设备状态' : '设备状态' }}
            <span class="badge" :class="connected ? 'ok' : ''">{{ connected ? '已连接' : '未连接' }}</span>
          </div>
          <div class="row">
            <button type="button" class="sm primary" :disabled="!connected" @click="syncTime">一键同步时间</button>
            <button v-if="!isMobile" id="btn-ov-discover" type="button" class="sm" @click="discoverLan">发现设备</button>
          </div>
        </div>

        <div class="kv-grid">
          <div class="kv"><div class="k">SERIAL</div><div class="v">{{ state?.epm?.serial || '—' }}</div></div>
          <div class="kv"><div class="k">MODEL / SCREEN</div><div class="v">{{ state?.epm?.model || '—' }} {{ state?.epm?.screen || '' }}</div></div>
          <div class="kv">
            <div class="k">ONBOARD FLASH</div>
            <div class="v">{{ state?.epm?.nand_total ? `${fmtSize(state.epm.nand_free)} / ${fmtSize(state.epm.nand_total)}` : '—' }}</div>
          </div>
          <div class="kv"><div class="k">TF CARD</div><div class="v">{{ state?.epm?.sd_mounted ? '已挂载 (0:/)' : '未插入' }}</div></div>
          <div class="kv"><div class="k">ACTIVE SLOT</div><div class="v">{{ state?.ota?.booted_slot || '—' }}</div></div>
          <div class="kv"><div class="k">TIME SYNC</div><div class="v">{{ state?.time_sync?.synced_at || '未同步' }}</div></div>
        </div>
      </div>

      <!-- Quick Theme Bar -->
      <div class="card">
        <div class="card-hdr">
          <div class="card-title">主题快捷切换</div>
          <button type="button" class="sm ghost" @click="emit('navigate', 'themes')">管理主题包 ›</button>
        </div>
        <div class="theme-pills">
          <button
            v-for="t in OFFICIAL_THEMES"
            :key="t.id"
            type="button"
            class="sm"
            :disabled="!state?.epm?.connected"
            @click="quickTheme(t.id)"
          >
            <span class="dot" :style="{ background: t.accent }"></span>
            <span>{{ t.name }}{{ t.builtin ? ' (内置默认)' : '' }}</span>
          </button>
        </div>
      </div>

      <!-- Compact Remote Control -->
      <div class="card">
        <div class="card-hdr">
          <div class="card-title">精简遥控</div>
          <div class="row">
            <button type="button" class="sm danger" :disabled="!connected || cmdBusy" @click="sendCmd('reboot', '确定安全重启设备吗？')">重启</button>
            <button v-if="!isMobile" type="button" class="sm amber" :disabled="!connected || cmdBusy" @click="sendCmd('reboot bl', '确定进入 Bootloader 救砖模式吗？')">进 Bootloader</button>
          </div>
        </div>
        <div class="remote-4">
          <button type="button" :disabled="!connected || cmdBusy" @click="sendCmd('ui key left')">◀ KEY1 上/左</button>
          <button type="button" :disabled="!connected || cmdBusy" @click="sendCmd('ui key right')">▶ KEY2 下/右</button>
          <button type="button" class="primary" :disabled="!connected || cmdBusy" @click="sendCmd('ui key enter')">● KEY3 确认</button>
          <button type="button" :disabled="!connected || cmdBusy" @click="sendCmd('ui key esc')">↩ KEY4 返回</button>
        </div>
        <div class="row">
          <button type="button" class="sm" :disabled="!connected || cmdBusy" @click="sendCmd('ui scr hide')">待机视频</button>
          <button type="button" class="sm" :disabled="!connected || cmdBusy" @click="sendCmd('ui scr main')">主菜单</button>
          <button type="button" class="sm" :disabled="!connected || cmdBusy" @click="sendCmd('ui scr op')">干员列表</button>
          <button type="button" class="sm" :disabled="!connected || cmdBusy" @click="sendCmd('ui scr app')">应用列表</button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.overview-stack {
  display: flex;
  flex-direction: column;
  gap: 14px;
  min-width: 0;
}
.grid-overview.is-single .overview-stack {
  gap: 10px;
}
.grid-overview.is-single .card {
  padding: 12px;
  gap: 10px;
}
.grid-overview.is-single .kv-grid {
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 6px;
}
.grid-overview.is-single .kv {
  padding: 7px 9px;
}
.snap-box {
  width: 100%;
  aspect-ratio: 9 / 16;
  max-height: 410px;
  background: var(--term-bg);
  border: 1px solid var(--border-strong);
  display: flex;
  align-items: center;
  justify-content: center;
  overflow: hidden;
}
.snap-box img {
  width: 100%;
  height: 100%;
  object-fit: contain;
}
.theme-pills {
  display: flex;
  flex-wrap: wrap;
  gap: 8px;
}
.dot {
  width: 10px;
  height: 10px;
  display: inline-block;
  border: 1px solid rgba(0, 0, 0, 0.25);
}
.remote-4 {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 8px;
}
</style>
