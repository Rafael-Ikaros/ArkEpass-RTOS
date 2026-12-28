<script setup lang="ts">
import { onMounted, ref } from 'vue';
import { apiGet, apiPost, fmtSize, type AppStateResponse } from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
}>();

interface OperatorItem {
  id: string;
  name: string;
  code?: string;
  faction?: string;
  author?: string;
  size?: number;
  cached?: boolean;
  installed_flash?: boolean;
  installed_sd?: boolean;
}

const search = ref('');
const faction = ref('');
const factions = ref<string[]>([]);
const page = ref(1);
const totalPages = ref(1);
const totalCount = ref(0);
const items = ref<OperatorItem[]>([]);
const toSD = ref(false);
const loading = ref(false);

async function loadPage(p = 1) {
  loading.value = true;
  page.value = p;
  try {
    const q = new URLSearchParams({
      page: String(p),
      page_size: '24',
      q: search.value.trim(),
      faction: faction.value,
    });
    const res = await apiGet<{
      items?: OperatorItem[];
      total?: number;
      total_pages?: number;
      factions?: string[];
    }>(`/api/store/operators/page?${q.toString()}`);
    items.value = res.items || [];
    totalCount.value = res.total || 0;
    totalPages.value = Math.max(1, res.total_pages || 1);
    if (res.factions && res.factions.length) {
      factions.value = res.factions;
    }
  } catch (err) {
    emit('toast', `加载干员库失败: ${(err as Error).message}`);
  } finally {
    loading.value = false;
  }
}

async function refreshStore() {
  try {
    const res = await apiPost<{ message?: string }>('/api/store/refresh', { target: 'operators' });
    emit('toast', res.message || '正在刷新干员商店索引…');
    window.setTimeout(() => loadPage(1), 1200);
  } catch (err) {
    emit('toast', `刷新失败: ${(err as Error).message}`);
  }
}

async function installOperator(op: OperatorItem) {
  try {
    const res = await apiPost<{ message?: string }>('/api/store/operators/install', {
      id: op.id,
      to_sd: toSD.value,
    });
    emit('toast', res.message || `已开始安装 ${op.name}`);
    emit('refresh');
  } catch (err) {
    emit('toast', `安装失败: ${(err as Error).message}`);
  }
}

async function uninstallOperator(op: OperatorItem) {
  if (!window.confirm(`确定从设备卸载干员「${op.name}」吗？`)) return;
  try {
    const res = await apiPost<{ message?: string }>('/api/store/operators/uninstall', {
      id: op.id,
      to_sd: toSD.value,
    });
    emit('toast', res.message || `已卸载 ${op.name}`);
    emit('refresh');
    await loadPage(page.value);
  } catch (err) {
    emit('toast', `卸载失败: ${(err as Error).message}`);
  }
}

onMounted(() => loadPage(1));
</script>

<template>
  <div class="card card-accent">
    <div class="card-hdr">
      <div class="card-title">
        云端干员商店
        <span class="badge info">{{ totalCount }} 名干员</span>
      </div>
      <div class="row">
        <div class="seg">
          <button type="button" :class="{ active: !toSD }" @click="toSD = false">Flash (1:/assets)</button>
          <button type="button" :class="{ active: toSD }" :disabled="!state?.epm?.sd_mounted" @click="toSD = true">TF 卡 (0:/assets)</button>
        </div>
        <button type="button" class="sm primary" @click="refreshStore">同步云端库</button>
      </div>
    </div>

    <div class="row">
      <input
        v-model="search"
        type="search"
        placeholder="搜索干员中文名 / 英文代号 / 作者…"
        style="flex:1;min-width:180px"
        @keyup.enter="loadPage(1)"
      />
      <select v-model="faction" @change="loadPage(1)">
        <option value="">全部阵营</option>
        <option v-for="f in factions" :key="f" :value="f">{{ f }}</option>
      </select>
      <button type="button" class="sm" @click="loadPage(1)">筛选</button>
    </div>

    <div v-if="loading" class="muted">正在加载干员分页数据…</div>
    <div v-else-if="!items.length" class="muted">暂无干员数据，点击「同步云端库」拉取最新目录。</div>
    <div v-else class="op-grid">
      <div v-for="op in items" :key="op.id" class="op-card">
        <div class="op-head">
          <img class="op-img" :src="`/api/store/operators/preview/${encodeURIComponent(op.id)}`" alt="" loading="lazy" />
          <div style="min-width:0;flex:1">
            <div style="font-weight:700;overflow:hidden;text-overflow:ellipsis;white-space:nowrap">{{ op.name }}</div>
            <div class="muted mono" style="font-size:11px">{{ op.faction || op.code || op.id }}</div>
            <div class="muted mono" style="font-size:11px">{{ fmtSize(op.size) }}</div>
          </div>
        </div>
        <div class="row spread">
          <span v-if="op.installed_flash || op.installed_sd" class="badge ok">已安装</span>
          <span v-else-if="op.cached" class="badge info">已缓存</span>
          <span v-else class="badge">云端</span>
          <div class="row">
            <button type="button" class="sm primary" :disabled="!state?.epm?.connected || state?.busy" @click="installOperator(op)">安装</button>
            <button
              v-if="op.installed_flash || op.installed_sd"
              type="button"
              class="sm danger"
              :disabled="!state?.epm?.connected || state?.busy"
              @click="uninstallOperator(op)"
            >
              卸载
            </button>
          </div>
        </div>
      </div>
    </div>

    <div class="row spread">
      <span class="muted mono">第 {{ page }} / {{ totalPages }} 页</span>
      <div class="row">
        <button type="button" class="sm" :disabled="page <= 1 || loading" @click="loadPage(page - 1)">上一页</button>
        <button type="button" class="sm" :disabled="page >= totalPages || loading" @click="loadPage(page + 1)">下一页</button>
      </div>
    </div>
  </div>
</template>

<style scoped>
.op-grid {
  display: grid;
  grid-template-columns: repeat(auto-fill, minmax(230px, 1fr));
  gap: 10px;
}
.op-card {
  background: var(--surface-sub);
  border: 1px solid var(--border);
  padding: 10px;
  display: flex;
  flex-direction: column;
  gap: 8px;
}
.op-head {
  display: flex;
  align-items: center;
  gap: 10px;
}
.op-img {
  width: 48px;
  height: 48px;
  object-fit: cover;
  border: 1px solid var(--border);
  background: var(--surface);
  flex-shrink: 0;
}
</style>
