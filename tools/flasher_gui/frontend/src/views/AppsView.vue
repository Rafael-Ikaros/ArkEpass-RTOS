<script setup lang="ts">
import { computed, ref } from 'vue';
import { apiPost, fmtSize, type AppCatalogItem, type AppStateResponse } from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
}>();

const search = ref('');
const catalog = computed(() => props.state?.apps?.catalog || []);
const filtered = computed(() => {
  const q = search.value.trim().toLowerCase();
  if (!q) return catalog.value;
  return catalog.value.filter(
    (a) =>
      a.name.toLowerCase().includes(q) ||
      a.slug.toLowerCase().includes(q) ||
      (a.desc || '').toLowerCase().includes(q)
  );
});

async function setTargetSD(toSD: boolean) {
  await apiPost('/api/apps/target', { to_sd: toSD });
  emit('refresh');
}

async function toggleApp(slug: string) {
  const idx = catalog.value.findIndex((a) => a.slug === slug);
  if (idx < 0) return;
  await apiPost('/api/apps/toggle', { index: idx });
  emit('refresh');
}

async function installSelected() {
  try {
    const res = await apiPost<{ message?: string }>('/api/apps/install');
    emit('toast', res.message || '开始安装选中应用…');
    emit('refresh');
  } catch (err) {
    emit('toast', `安装失败: ${(err as Error).message}`);
  }
}

async function uninstallSelected() {
  try {
    const res = await apiPost<{ message?: string }>('/api/apps/uninstall');
    emit('toast', res.message || '开始卸载选中应用…');
    emit('refresh');
  } catch (err) {
    emit('toast', `卸载失败: ${(err as Error).message}`);
  }
}

async function refreshCloudApps() {
  try {
    const res = await apiPost<{ message?: string }>('/api/store/refresh', { target: 'apps' });
    emit('toast', res.message || '正在刷新云端应用商店…');
    emit('refresh');
  } catch (err) {
    emit('toast', `刷新失败: ${(err as Error).message}`);
  }
}

async function installSingle(item: AppCatalogItem) {
  if (!item.selected) {
    await toggleApp(item.slug);
  }
  await installSelected();
}
</script>

<template>
  <div class="card card-accent">
    <div class="card-hdr">
      <div class="card-title">
        应用商店与已装管理
        <span class="badge info">{{ catalog.length }} 款应用</span>
      </div>
      <div class="row">
        <div class="seg">
          <button type="button" :class="{ active: !state?.apps?.to_sd }" @click="setTargetSD(false)">Flash (1:/apps)</button>
          <button type="button" :class="{ active: state?.apps?.to_sd }" :disabled="!state?.epm?.sd_mounted" @click="setTargetSD(true)">TF 卡 (0:/apps)</button>
        </div>
        <button type="button" class="sm" @click="refreshCloudApps">刷新云端</button>
        <button type="button" class="sm primary" :disabled="!state?.epm?.connected || state?.busy" @click="installSelected">安装选中</button>
        <button type="button" class="sm danger" :disabled="!state?.epm?.connected || state?.busy" @click="uninstallSelected">卸载选中</button>
      </div>
    </div>

    <div class="row">
      <input v-model="search" type="search" placeholder="搜索应用名称 / slug / 简介…" style="flex:1;min-width:180px" />
      <button
        v-if="(state?.apps?.outdated_count || 0) > 0"
        type="button"
        class="sm amber"
        :disabled="!state?.epm?.connected || state?.busy"
        @click="apiPost('/api/apps/update-all').then((r: any) => { emit('toast', r.message || '开始更新'); emit('refresh'); })"
      >
        一键更新 {{ state?.apps?.outdated_count }} 款过期应用
      </button>
    </div>

    <div class="app-grid">
      <div v-for="app in filtered" :key="app.slug" class="app-card" :class="{ sel: app.selected }">
        <div class="row spread" style="align-items:flex-start">
          <div class="row" style="align-items:center;flex:1;min-width:0">
            <img class="app-ico" :src="`/api/apps/icon/${encodeURIComponent(app.slug)}`" alt="" loading="lazy" />
            <div style="min-width:0;flex:1">
              <div style="font-weight:700">{{ app.name }}</div>
              <div class="muted mono" style="font-size:11px">{{ app.slug }} · v{{ app.version }} · {{ fmtSize(app.size) }}</div>
            </div>
          </div>
          <input type="checkbox" :checked="app.selected" @change="toggleApp(app.slug)" />
        </div>
        <div class="muted">{{ app.desc || '暂无简介' }}</div>
        <div class="row spread">
          <span v-if="app.installed_flash || app.installed_sd" class="badge ok">已装 {{ app.installed_version || '' }}</span>
          <span v-else class="badge">{{ app.source || 'cloud' }}</span>
          <button type="button" class="sm primary" :disabled="!state?.epm?.connected || state?.busy" @click="installSingle(app)">安装</button>
        </div>
      </div>
    </div>
  </div>
</template>

<style scoped>
.app-grid {
  display: grid;
  grid-template-columns: repeat(auto-fill, minmax(250px, 1fr));
  gap: 10px;
}
.app-card {
  background: var(--surface-sub);
  border: 1px solid var(--border);
  padding: 12px;
  display: flex;
  flex-direction: column;
  gap: 8px;
}
.app-card.sel {
  border-color: var(--accent);
}
.app-ico {
  width: 40px;
  height: 40px;
  object-fit: contain;
  border: 1px solid var(--border);
  background: var(--surface);
  flex-shrink: 0;
}
</style>
