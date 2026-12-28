<script setup lang="ts">
import { onMounted, ref } from 'vue';
import { apiGet, apiPost, apiUpload, fmtSize, type AppStateResponse, type EPMFileEntry } from '../api/client';

const props = defineProps<{
  state: AppStateResponse | null;
  isMobile: boolean;
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
}>();

const drive = ref('1:');
const curPath = ref('1:/');
const sdMounted = ref(false);
const entries = ref<EPMFileEntry[]>([]);
const loading = ref(false);
const viewMode = ref<'grid' | 'list'>('grid');
const fileInput = ref<HTMLInputElement | null>(null);

async function loadDir(targetPath: string) {
  loading.value = true;
  try {
    const res = await apiGet<{
      ok?: boolean;
      error?: string;
      drive: string;
      path: string;
      sd_mounted: boolean;
      entries: EPMFileEntry[];
    }>(`/api/files/list?path=${encodeURIComponent(targetPath)}`);
    if (res.error) {
      emit('toast', res.error);
      entries.value = [];
      return;
    }
    drive.value = res.drive || '1:';
    curPath.value = res.path || targetPath;
    sdMounted.value = Boolean(res.sd_mounted);
    entries.value = res.entries || [];
  } catch (err) {
    emit('toast', `读取目录失败: ${(err as Error).message}`);
  } finally {
    loading.value = false;
  }
}

function goUp() {
  const clean = curPath.value.replace(/\/+$/, '');
  const prefix = `${drive.value}/`;
  if (clean.length <= prefix.length) return;
  const idx = clean.lastIndexOf('/');
  const parent = idx <= 2 ? prefix : clean.slice(0, idx);
  void loadDir(parent);
}

function jumpSub(sub: string) {
  void loadDir(sub ? `${drive.value}/${sub}` : `${drive.value}/`);
}

async function createDir() {
  const name = window.prompt('输入新建文件夹名称：');
  if (!name || !name.trim()) return;
  try {
    await apiPost('/api/files/mkdir', { dir: curPath.value, name: name.trim() });
    emit('toast', `已新建文件夹 ${name.trim()}`);
    await loadDir(curPath.value);
  } catch (err) {
    emit('toast', `新建失败: ${(err as Error).message}`);
  }
}

async function deleteEntry(e: EPMFileEntry) {
  if (e.protected) return;
  const label = e.display_name ? `${e.display_name} (${e.name})` : e.name;
  if (!window.confirm(`确定删除「${label}」吗？`)) return;
  try {
    await apiPost('/api/files/delete', { path: e.path });
    emit('toast', `已删除 ${label}`);
    await loadDir(curPath.value);
  } catch (err) {
    emit('toast', `删除失败: ${(err as Error).message}`);
  }
}

async function onUploadChange(ev: Event) {
  const inp = ev.target as HTMLInputElement;
  const files = inp.files ? Array.from(inp.files) : [];
  inp.value = '';
  if (!files.length) return;
  for (const f of files) {
    const fd = new FormData();
    fd.append('dir', curPath.value);
    fd.append('file', f);
    try {
      await apiUpload('/api/files/upload', fd);
      emit('toast', `已上传 ${f.name}`);
    } catch (err) {
      emit('toast', `上传 ${f.name} 失败: ${(err as Error).message}`);
    }
  }
  await loadDir(curPath.value);
}

function downloadFile(e: EPMFileEntry) {
  window.open(`/api/files/download?path=${encodeURIComponent(e.path)}`, '_blank');
}

function kindTag(e: EPMFileEntry): string {
  if (e.kind === 'operator') return 'OP';
  if (e.kind === 'app') return 'APP';
  if (e.kind === 'theme') return 'THM';
  if (e.kind === 'image') return 'IMG';
  if (e.kind === 'video') return 'VID';
  return e.is_dir ? 'DIR' : 'FILE';
}

onMounted(() => {
  if (props.state?.epm?.connected) {
    void loadDir(curPath.value);
  }
});
</script>

<template>
  <div class="card card-accent">
    <div class="card-hdr">
      <div class="row">
        <div class="seg">
          <button type="button" :class="{ active: drive === '1:' }" @click="loadDir('1:/')">Flash (1:/)</button>
          <button type="button" :class="{ active: drive === '0:' }" :disabled="!sdMounted && !state?.epm?.sd_mounted" @click="loadDir('0:/')">TF 卡 (0:/)</button>
        </div>
        <span class="badge mono">{{ curPath }}</span>
      </div>

      <div class="row">
        <div class="seg">
          <button type="button" :class="{ active: viewMode === 'grid' }" @click="viewMode = 'grid'">网格</button>
          <button type="button" :class="{ active: viewMode === 'list' }" @click="viewMode = 'list'">列表</button>
        </div>
        <button type="button" class="sm" :disabled="loading" @click="goUp">上级</button>
        <button type="button" class="sm" :disabled="loading" @click="loadDir(curPath)">刷新</button>
        <button type="button" class="sm" :disabled="!state?.epm?.connected" @click="createDir">新建目录</button>
        <button type="button" class="sm primary" :disabled="!state?.epm?.connected" @click="fileInput?.click()">上传</button>
        <input ref="fileInput" type="file" multiple style="display:none" @change="onUploadChange" />
      </div>
    </div>

    <div class="row">
      <button type="button" class="sm ghost" @click="jumpSub('')">根目录</button>
      <button type="button" class="sm ghost" @click="jumpSub('assets')">干员 (assets)</button>
      <button type="button" class="sm ghost" @click="jumpSub('apps')">应用 (apps)</button>
      <button type="button" class="sm ghost" @click="jumpSub('themes')">主题 (themes)</button>
      <button type="button" class="sm ghost" @click="jumpSub('dispimg')">扩列图 (dispimg)</button>
    </div>

    <div v-if="!state?.epm?.connected" class="muted">请先连接 EPM 设备后浏览设备文件（支持自动展示干员/应用/主题中文名与缩略图）。</div>
    <div v-else-if="loading" class="muted">正在读取目录与元数据…</div>
    <div v-else-if="!entries.length" class="muted">当前目录为空。</div>

    <!-- Grid Card View -->
    <div v-else-if="viewMode === 'grid'" class="fm-grid">
      <div v-for="e in entries" :key="e.path" class="fm-card">
        <div class="fm-card-top" @click="e.is_dir ? loadDir(e.path) : undefined" :style="{ cursor: e.is_dir ? 'pointer' : 'default' }">
          <img v-if="e.thumb_url" class="fm-thumb" :src="e.thumb_url" alt="" loading="lazy" />
          <div v-else class="fm-ph">{{ kindTag(e) }}</div>
          <div style="min-width:0;flex:1">
            <div class="fm-title">{{ e.display_name || e.name }}</div>
            <div class="muted mono" style="font-size:11px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap">
              {{ e.subtitle || (e.display_name && e.display_name !== e.name ? e.name : (e.is_dir ? '目录' : fmtSize(e.size))) }}
            </div>
          </div>
        </div>
        <div class="row spread">
          <span class="badge">{{ e.protected ? '受保护' : (e.is_dir ? 'DIR' : fmtSize(e.size)) }}</span>
          <div class="row">
            <button v-if="e.is_dir" type="button" class="sm" @click="loadDir(e.path)">打开</button>
            <button v-else type="button" class="sm" @click="downloadFile(e)">下载</button>
            <button type="button" class="sm danger" :disabled="e.protected" @click="deleteEntry(e)">删除</button>
          </div>
        </div>
      </div>
    </div>

    <!-- Compact List View -->
    <div v-else style="overflow-x:auto">
      <table class="fm-tbl">
        <thead>
          <tr><th>名称</th><th style="width:100px">大小</th><th style="width:160px">操作</th></tr>
        </thead>
        <tbody>
          <tr v-for="e in entries" :key="e.path">
            <td>
              <div class="row">
                <img v-if="e.thumb_url" class="fm-thumb-sm" :src="e.thumb_url" alt="" loading="lazy" />
                <span v-else class="badge">{{ kindTag(e) }}</span>
                <div>
                  <div class="fm-title" :style="{ cursor: e.is_dir ? 'pointer' : 'default' }" @click="e.is_dir ? loadDir(e.path) : undefined">
                    {{ e.display_name || e.name }}
                  </div>
                  <div v-if="e.subtitle || (e.display_name && e.display_name !== e.name)" class="muted mono" style="font-size:11px">
                    {{ [e.subtitle, e.display_name && e.display_name !== e.name ? e.name : ''].filter(Boolean).join(' · ') }}
                  </div>
                </div>
              </div>
            </td>
            <td class="mono muted">{{ e.is_dir ? 'DIR' : fmtSize(e.size) }}</td>
            <td>
              <div class="row">
                <button v-if="!e.is_dir" type="button" class="sm" @click="downloadFile(e)">下载</button>
                <button type="button" class="sm danger" :disabled="e.protected" @click="deleteEntry(e)">删除</button>
              </div>
            </td>
          </tr>
        </tbody>
      </table>
    </div>
  </div>
</template>

<style scoped>
.fm-grid {
  display: grid;
  grid-template-columns: repeat(auto-fill, minmax(230px, 1fr));
  gap: 10px;
}
.fm-card {
  background: var(--surface-sub);
  border: 1px solid var(--border);
  padding: 10px;
  display: flex;
  flex-direction: column;
  gap: 10px;
}
.fm-card-top {
  display: flex;
  align-items: center;
  gap: 10px;
}
.fm-thumb {
  width: 48px;
  height: 48px;
  object-fit: cover;
  border: 1px solid var(--border);
  background: var(--surface);
  flex-shrink: 0;
}
.fm-thumb-sm {
  width: 32px;
  height: 32px;
  object-fit: cover;
  border: 1px solid var(--border);
  flex-shrink: 0;
}
.fm-ph {
  width: 48px;
  height: 48px;
  border: 1px solid var(--border);
  background: var(--surface);
  color: var(--muted);
  font-family: var(--mono);
  font-size: 11px;
  font-weight: 700;
  display: flex;
  align-items: center;
  justify-content: center;
  flex-shrink: 0;
}
.fm-title {
  font-weight: 600;
  word-break: break-all;
}
.fm-tbl {
  width: 100%;
  border-collapse: collapse;
}
.fm-tbl th,
.fm-tbl td {
  padding: 8px 10px;
  border-bottom: 1px solid var(--border);
  text-align: left;
}
.fm-tbl th {
  background: var(--surface-sub);
  font-family: var(--mono);
  font-size: 11px;
  color: var(--muted);
}
</style>
