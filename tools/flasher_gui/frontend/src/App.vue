<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue';
import { apiGet, apiPost, type AppStateResponse } from './api/client';
import BootSplash from './components/BootSplash.vue';
import OverviewView from './views/OverviewView.vue';
import OperatorsView from './views/OperatorsView.vue';
import AppsView from './views/AppsView.vue';
import ThemesView from './views/ThemesView.vue';
import FilesView from './views/FilesView.vue';
import FlashView from './views/FlashView.vue';
import ToolsView from './views/ToolsView.vue';
import UpdateView from './views/UpdateView.vue';

type TabKey = 'overview' | 'operators' | 'apps' | 'themes' | 'files' | 'flash' | 'tools' | 'update';

const urlMobile = new URLSearchParams(window.location.search).get('mobile') === '1';
const state = ref<AppStateResponse | null>(null);
const activeTab = ref<TabKey>('overview');
const uiTheme = ref<'rhine' | 'prts'>(localStorage.getItem('arkepass_ui_theme') === 'prts' ? 'prts' : 'rhine');
const splashVisible = ref(localStorage.getItem('arkepass_ui_skip_intro') !== '1');
const toastMsg = ref('');
const logLines = ref<string[]>([]);
let logSeq = 0;
let pollTimer: number | null = null;
let toastTimer: number | null = null;

const isMobile = computed(() => {
  if (urlMobile) return true;
  if (state.value?.mobile_mode === true) return true;
  if (state.value?.capabilities?.mobile === true) return true;
  return false;
});

const updateInfo = computed(() => state.value?.update);

const desktopNav: Array<{ id: TabKey; num: string; label: string; group: string }> = [
  { id: 'overview', num: '01', label: '设备概览', group: 'DEVICE // 设备' },
  { id: 'operators', num: '02', label: '干员商店', group: 'DEVICE // 设备' },
  { id: 'apps', num: '03', label: '应用商店', group: 'DEVICE // 设备' },
  { id: 'themes', num: '04', label: '主题外观', group: 'DEVICE // 设备' },
  { id: 'files', num: '05', label: '文件管理', group: 'SYSTEM // 系统' },
  { id: 'flash', num: '06', label: '固件刷机', group: 'SYSTEM // 系统' },
  { id: 'tools', num: '07', label: '桌面工具', group: 'SYSTEM // 系统' },
  { id: 'update', num: '08', label: '更新与关于', group: 'SYSTEM // 系统' },
];

const mobileNav: Array<{ id: TabKey; num: string; label: string }> = [
  { id: 'overview', num: '01', label: '概览' },
  { id: 'operators', num: '02', label: '干员' },
  { id: 'apps', num: '03', label: '应用' },
  { id: 'files', num: '05', label: '文件' },
  { id: 'update', num: '08', label: '升级' },
];

const currentTabMeta = computed(() => {
  const found = desktopNav.find((n) => n.id === activeTab.value);
  return found || desktopNav[0];
});

function showToast(msg: string) {
  toastMsg.value = msg;
  if (toastTimer !== null) window.clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => {
    toastMsg.value = '';
  }, 3200);
}

function applyTheme(t: 'rhine' | 'prts') {
  uiTheme.value = t;
  document.documentElement.setAttribute('data-theme', t);
  localStorage.setItem('arkepass_ui_theme', t);
}

function toggleTheme() {
  applyTheme(uiTheme.value === 'prts' ? 'rhine' : 'prts');
}

function replayIntro() {
  splashVisible.value = true;
}

async function pollState() {
  try {
    const res = await apiGet<AppStateResponse>(`/api/state?log_since=${logSeq}`);
    state.value = res;
    if (res.logs && res.logs.length > 0) {
      for (const l of res.logs) {
        if (l.seq > logSeq) logSeq = l.seq;
        logLines.value.push(l.line);
      }
      if (logLines.value.length > 400) {
        logLines.value.splice(0, logLines.value.length - 400);
      }
    }
    if (isMobile.value && (activeTab.value === 'flash' || activeTab.value === 'tools')) {
      activeTab.value = 'overview';
    }
  } catch {
    // Ignore transient poll errors while backend starts or restarts
  }
}

async function selectDevice(id: string) {
  try {
    await apiPost('/api/device/select', { id });
    showToast('已切换目标设备');
    await pollState();
  } catch (err) {
    showToast(`切换设备失败: ${(err as Error).message}`);
  }
}

async function probeAll() {
  try {
    await apiPost('/api/probe-all');
    showToast('正在探测设备连接…');
    window.setTimeout(pollState, 600);
  } catch (err) {
    showToast(`探测失败: ${(err as Error).message}`);
  }
}

onMounted(() => {
  applyTheme(uiTheme.value);
  (window as unknown as { __epHandleBack?: () => string }).__epHandleBack = () => {
    if (splashVisible.value) {
      splashVisible.value = false;
      return 'handled';
    }
    if (activeTab.value !== 'overview') {
      activeTab.value = 'overview';
      return 'handled';
    }
    return 'none';
  };
  void pollState();
  pollTimer = window.setInterval(pollState, 1500);
});

onBeforeUnmount(() => {
  delete (window as unknown as { __epHandleBack?: () => string }).__epHandleBack;
  if (pollTimer !== null) window.clearInterval(pollTimer);
  if (toastTimer !== null) window.clearTimeout(toastTimer);
});
</script>

<template>
  <BootSplash :visible="splashVisible" :theme="uiTheme" @done="splashVisible = false" />

  <div class="shell" :class="{ 'is-mobile': isMobile }">
    <!-- Desktop Sidebar -->
    <aside v-if="!isMobile" class="sidebar">
      <div class="brand-box">
        <img class="brand-logo" :src="'/logo.png'" alt="ArkEPass" />
        <div>
          <div class="brand-title">EP设备管理器</div>
          <div class="brand-ver">{{ state?.app_version || 'v1.4.1' }}</div>
        </div>
      </div>

      <div class="conn-pill" :class="{ online: state?.epm?.connected }">
        <span class="conn-dot"></span>
        <span>{{ state?.epm?.connected ? (state.epm.serial?.slice(-8) || 'EPM ONLINE') : 'OFFLINE' }}</span>
      </div>

      <nav class="side-nav">
        <div class="nav-grp">DEVICE // 设备</div>
        <button
          v-for="item in desktopNav.slice(0, 4)"
          :key="item.id"
          type="button"
          class="nav-item"
          :class="{ active: activeTab === item.id }"
          @click="activeTab = item.id"
        >
          <span class="nav-num">{{ item.num }}</span>
          <span>{{ item.label }}</span>
        </button>

        <div class="nav-grp">SYSTEM // 系统</div>
        <button
          v-for="item in desktopNav.slice(4)"
          :key="item.id"
          type="button"
          class="nav-item"
          :class="{ active: activeTab === item.id }"
          @click="activeTab = item.id"
        >
          <span class="nav-num">{{ item.num }}</span>
          <span>{{ item.label }}</span>
        </button>
      </nav>

      <div class="side-foot">
        <button type="button" class="sm" @click="probeAll">重新探测设备</button>
      </div>
    </aside>

    <!-- Main Workspace -->
    <div class="main-col">
      <header class="topbar">
        <div class="topbar-left">
          <img v-if="isMobile" class="brand-logo" :src="'/logo.png'" alt="EP" style="width:26px;height:26px" />
          <span class="page-code">{{ currentTabMeta.num }} //</span>
          <h1 class="page-title">{{ currentTabMeta.label }}</h1>
        </div>

        <div class="row">
          <select
            v-if="state?.epm?.devices && state.epm.devices.length > 1"
            :value="state.epm.selected_id"
            style="max-width:170px"
            @change="selectDevice(($event.target as HTMLSelectElement).value)"
          >
            <option v-for="d in state.epm.devices" :key="d.id" :value="d.id">
              {{ d.label || d.serial || d.id }}
            </option>
          </select>
          <button type="button" class="sm" @click="toggleTheme">
            {{ uiTheme === 'prts' ? 'PRTS 深色' : '莱茵浅色' }}
          </button>
          <button v-if="!isMobile" type="button" class="sm ghost" @click="replayIntro">重播开场</button>
          <span v-if="isMobile" class="badge" :class="state?.epm?.connected ? 'ok' : ''">
            {{ state?.epm?.connected ? 'EPM 已连' : '未连接' }}
          </span>
        </div>
      </header>

      <main class="workspace">
        <!-- Strict App Update Banner: only shown when app_update_available === true -->
        <div v-if="updateInfo?.app_update_available === true" class="banner-update">
          <span>
            发现新版本 <strong>{{ isMobile ? updateInfo.android_latest?.version : updateInfo.toolbox_latest?.version }}</strong>
            （当前 {{ updateInfo.app_version }}）
          </span>
          <button type="button" class="sm primary" @click="activeTab = 'update'">前往升级</button>
        </div>

        <!-- Global Progress Bar -->
        <div v-if="state?.busy" class="prog-wrap">
          <div class="row spread">
            <span>{{ state.progress.stage || '执行中…' }}</span>
            <span class="mono">{{ state.progress.pct }}%</span>
          </div>
          <div class="prog-bar">
            <div class="prog-fill" :style="{ width: `${Math.max(2, state.progress.pct)}%` }"></div>
          </div>
        </div>

        <OverviewView
          v-if="activeTab === 'overview'"
          :state="state"
          :is-mobile="isMobile"
          @toast="showToast"
          @refresh="pollState"
          @navigate="(t) => (activeTab = t)"
        />
        <OperatorsView
          v-else-if="activeTab === 'operators'"
          :state="state"
          @toast="showToast"
          @refresh="pollState"
        />
        <AppsView
          v-else-if="activeTab === 'apps'"
          :state="state"
          @toast="showToast"
          @refresh="pollState"
        />
        <ThemesView
          v-else-if="activeTab === 'themes'"
          :state="state"
          @toast="showToast"
          @refresh="pollState"
        />
        <FilesView
          v-else-if="activeTab === 'files'"
          :state="state"
          :is-mobile="isMobile"
          @toast="showToast"
        />
        <FlashView
          v-else-if="activeTab === 'flash' && !isMobile"
          :state="state"
          @toast="showToast"
          @refresh="pollState"
        />
        <ToolsView
          v-else-if="activeTab === 'tools' && !isMobile"
          :state="state"
          :logs="logLines"
          @toast="showToast"
          @refresh="pollState"
        />
        <UpdateView
          v-else-if="activeTab === 'update'"
          :state="state"
          :is-mobile="isMobile"
          @toast="showToast"
          @refresh="pollState"
        />
      </main>
    </div>

    <!-- Mobile 5-Tab Bottom Navigation -->
    <nav v-if="isMobile" class="mobile-nav">
      <button
        v-for="item in mobileNav"
        :key="item.id"
        type="button"
        class="mob-btn"
        :class="{ active: activeTab === item.id }"
        @click="activeTab = item.id"
      >
        <span class="mono">{{ item.num }}</span>
        <span>{{ item.label }}</span>
      </button>
    </nav>

    <div v-if="toastMsg" class="toast">{{ toastMsg }}</div>
  </div>
</template>
