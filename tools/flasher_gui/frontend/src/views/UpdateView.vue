<script setup lang="ts">
import { computed, ref } from 'vue';
import { apiPost, type AppStateResponse } from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
  isMobile: boolean;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
}>();

const checking = ref(false);
const upd = computed(() => props.state?.update);
const latestAppVersion = computed(() => {
  if (!upd.value) return '—';
  return props.isMobile
    ? upd.value.android_latest?.version || upd.value.app_version
    : upd.value.toolbox_latest?.version || upd.value.app_version;
});

// Mobile mode strictly displays only Standard firmware OTA variants (no Lite, no FEL)
const visibleVariants = computed(() => {
  const list = upd.value?.firmware_variants || [];
  if (props.isMobile) {
    return list.filter((v) => v.id.toLowerCase() !== 'lite');
  }
  return list;
});

async function checkUpdates() {
  checking.value = true;
  try {
    await apiPost('/api/update/check');
    emit('toast', '正在检查云端最新版本…');
    window.setTimeout(() => emit('refresh'), 1200);
  } catch (err) {
    emit('toast', `检查更新失败: ${(err as Error).message}`);
  } finally {
    checking.value = false;
  }
}

async function selfUpdate(force = false) {
  try {
    const res = await apiPost<{ message?: string }>('/api/update/self-update', { force });
    emit('toast', res.message || '开始下载新版安装包…');
    emit('refresh');
  } catch (err) {
    emit('toast', `更新失败: ${(err as Error).message}`);
  }
}

async function downloadAndOTAStandard() {
  try {
    const res = await apiPost<{ message?: string }>('/api/update/download-fw', { variant: 'standard', kind: 'epu' });
    emit('toast', res.message || '开始下载标准版固件…');
    emit('refresh');
  } catch (err) {
    emit('toast', `下载固件失败: ${(err as Error).message}`);
  }
}

async function startOTA() {
  if (!window.confirm('确定将已就绪的标准版固件写入设备非活动槽并重启试启吗？')) return;
  try {
    const res = await apiPost<{ message?: string }>('/api/ota/upgrade', { auto_reboot: true });
    emit('toast', res.message || '开始 A/B OTA 升级…');
    emit('refresh');
  } catch (err) {
    emit('toast', `OTA 升级失败: ${(err as Error).message}`);
  }
}

async function setMirror(prefix: string) {
  try {
    await apiPost('/api/update/config', { mirror_prefix: prefix });
    emit('toast', prefix ? `已切换加速镜像: ${prefix}` : '已切换为直连 GitHub');
    emit('refresh');
  } catch (err) {
    emit('toast', `保存镜像失败: ${(err as Error).message}`);
  }
}
</script>

<template>
  <!-- App Version & Built-in Updater -->
  <div class="card card-accent">
    <div class="card-hdr">
      <div class="card-title">
        {{ isMobile ? 'Android 配套端更新' : '桌面工具箱与关于' }}
        <span class="badge" :class="upd?.app_update_available === true ? 'warn' : 'ok'">
          {{ upd?.app_update_available === true ? '有新版本可用' : '已是最新' }}
        </span>
      </div>
      <div class="row">
        <button type="button" class="sm" :disabled="checking || upd?.checking" @click="checkUpdates">
          {{ checking || upd?.checking ? '检查中…' : '检查更新' }}
        </button>
        <button
          v-if="upd?.app_update_available === true"
          type="button"
          class="sm primary"
          @click="selfUpdate(false)"
        >
          立即更新到 {{ latestAppVersion }}
        </button>
      </div>
    </div>

    <div class="kv-grid">
      <div class="kv"><div class="k">当前版本</div><div class="v">{{ upd?.app_version || state?.app_version || 'v1.5.0' }}</div></div>
      <div class="kv"><div class="k">云端最新版本</div><div class="v">{{ latestAppVersion }}</div></div>
      <div class="kv"><div class="k">运行平台</div><div class="v">{{ state?.platform || 'desktop' }}{{ isMobile ? ' (mobile)' : '' }}</div></div>
      <div class="kv"><div class="k">上次检查</div><div class="v">{{ upd?.last_checked || '尚未检查' }}</div></div>
    </div>

    <div v-if="upd?.mirror_presets?.length" class="row">
      <span class="muted">下载镜像源：</span>
      <select :value="upd.config.mirror_prefix" @change="setMirror(($event.target as HTMLSelectElement).value)">
        <option v-for="m in upd.mirror_presets" :key="m.id" :value="m.prefix">{{ m.label }}</option>
      </select>
    </div>
  </div>

  <!-- Standard Firmware A/B OTA -->
  <div class="card">
    <div class="card-hdr">
      <div class="card-title">
        标准版固件 A/B OTA 升级
        <span class="badge" :class="upd?.device_firmware?.update_available ? 'warn' : 'ok'">
          {{ upd?.device_firmware?.connected ? (upd.device_firmware.update_available ? '可升级' : '设备已最新') : '设备未连接' }}
        </span>
      </div>
      <div class="row">
        <button type="button" class="sm" @click="downloadAndOTAStandard">下载最新标准版固件</button>
        <button type="button" class="sm primary" :disabled="!state?.epm?.connected || !state?.flash?.has_fw || state?.busy" @click="startOTA">
          执行免拆机 A/B OTA
        </button>
      </div>
    </div>

    <div class="kv-grid">
      <div class="kv"><div class="k">设备当前固件</div><div class="v">{{ upd?.device_firmware?.current_version || '—' }}</div></div>
      <div class="kv"><div class="k">云端最新固件</div><div class="v">{{ upd?.firmware_latest_version || '—' }}</div></div>
      <div class="kv"><div class="k">运行槽位</div><div class="v">{{ state?.ota?.booted_slot || '—' }}</div></div>
      <div class="kv"><div class="k">已就绪升级包</div><div class="v">{{ state?.bundle?.tag || '未加载' }}</div></div>
    </div>

    <div v-if="visibleVariants.length" class="row">
      <div v-for="v in visibleVariants" :key="v.id" class="kv" style="flex:1;min-width:200px">
        <div class="k">{{ v.label }}</div>
        <div class="v">{{ v.fw_tag }} · {{ v.epu_cached ? '已缓存到本地' : '云端可下载' }}</div>
      </div>
    </div>

    <div v-if="state?.ota?.available" class="row">
      <button type="button" class="sm" :disabled="!state.epm.connected" @click="apiPost('/api/ota/confirm').then(() => { emit('toast', '已确认当前槽位'); emit('refresh'); })">确认当前试启槽位</button>
      <button type="button" class="sm danger" :disabled="!state.epm.connected" @click="apiPost('/api/ota/rollback').then(() => { emit('toast', '已触发回滚'); emit('refresh'); })">回滚上一版本槽位</button>
    </div>
  </div>
</template>
