<script setup lang="ts">
import { ref } from 'vue';
import { apiPost, type AppStateResponse } from '../api/client';

defineProps<{
  state: AppStateResponse | null;
  logs: string[];
}>();

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
}>();

const wifiSsid = ref('');
const wifiPass = ref('');
const cliInput = ref('');
const cliOutput = ref('ArkEPass RTOS CLI 终端就绪。\n');
const bambuAccount = ref('');
const bambuCode = ref('');

async function scanWifi() {
  try {
    const res = await apiPost<{ message?: string }>('/api/wifi/scan');
    emit('toast', res.message || '正在扫描附近 2.4GHz 热点…');
    emit('refresh');
  } catch (err) {
    emit('toast', `扫描失败: ${(err as Error).message}`);
  }
}

async function joinWifi() {
  if (!wifiSsid.value.trim()) {
    emit('toast', '请输入 SSID');
    return;
  }
  try {
    await apiPost('/api/wifi/save', { ssid: wifiSsid.value.trim(), password: wifiPass.value });
    const res = await apiPost<{ message?: string }>('/api/wifi/join', {
      ssid: wifiSsid.value.trim(),
      password: wifiPass.value,
    });
    emit('toast', res.message || '已发送配网指令');
    emit('refresh');
  } catch (err) {
    emit('toast', `Wi-Fi 连接失败: ${(err as Error).message}`);
  }
}

async function runCli(cmd?: string) {
  const c = (cmd ?? cliInput.value).trim();
  if (!c) return;
  if (!cmd) cliInput.value = '';
  cliOutput.value += `$ ${c}\n`;
  try {
    const res = await apiPost<{ output?: string }>('/api/remote/cmd', { cmd: c });
    cliOutput.value += `${(res.output || '(OK)').trim()}\n`;
  } catch (err) {
    cliOutput.value += `[错误] ${(err as Error).message}\n`;
  }
}

async function toggleCast() {
  try {
    const res = await apiPost<{ message?: string }>('/api/cast/toggle');
    emit('toast', res.message || '已切换投屏状态');
    emit('refresh');
  } catch (err) {
    emit('toast', `投屏操作失败: ${(err as Error).message}`);
  }
}

async function togglePCMon() {
  try {
    const res = await apiPost<{ message?: string }>('/api/pcmon/toggle');
    emit('toast', res.message || '已切换硬件监控');
    emit('refresh');
  } catch (err) {
    emit('toast', `硬件监控失败: ${(err as Error).message}`);
  }
}

async function sendBambuCode() {
  try {
    const res = await apiPost<{ message?: string }>('/api/bambu/send-code', { account: bambuAccount.value.trim(), region: 'cn' });
    emit('toast', res.message || '验证码已发送');
  } catch (err) {
    emit('toast', `发送验证码失败: ${(err as Error).message}`);
  }
}

async function loginBambu() {
  try {
    const res = await apiPost<{ message?: string }>('/api/bambu/login', {
      account: bambuAccount.value.trim(),
      code: bambuCode.value.trim(),
      region: 'cn',
    });
    emit('toast', res.message || '拓竹账号登录成功');
    emit('refresh');
  } catch (err) {
    emit('toast', `登录失败: ${(err as Error).message}`);
  }
}
</script>

<template>
  <div class="grid-2">
    <!-- Wi-Fi Provisioning -->
    <div class="card card-accent">
      <div class="card-hdr">
        <div class="card-title">
          Wi-Fi 配网 (XR819)
          <span class="badge" :class="state?.wifi?.status?.connected ? 'ok' : ''">
            {{ state?.wifi?.status?.connected ? state.wifi.status.ip : '未连接' }}
          </span>
        </div>
        <button type="button" class="sm primary" :disabled="state?.wifi?.busy" @click="scanWifi">扫描热点</button>
      </div>

      <div v-if="state?.wifi?.aps?.length" class="row">
        <button
          v-for="ap in state.wifi.aps.slice(0, 8)"
          :key="ap.ssid"
          type="button"
          class="sm"
          @click="wifiSsid = ap.ssid"
        >
          {{ ap.ssid }} ({{ ap.rssi }}dBm)
        </button>
      </div>

      <div class="form-grid">
        <div class="field"><label>SSID</label><input v-model="wifiSsid" type="text" placeholder="热点名称" /></div>
        <div class="field"><label>密码</label><input v-model="wifiPass" type="password" placeholder="开放网络留空" /></div>
      </div>

      <div class="row">
        <button type="button" class="primary" @click="joinWifi">保存并连接</button>
        <button type="button" class="sm" @click="apiPost('/api/wifi/disconnect').then(() => emit('refresh'))">断开</button>
        <button type="button" class="sm danger" @click="apiPost('/api/wifi/clear').then(() => emit('refresh'))">清除</button>
      </div>
    </div>

    <!-- Desktop Services: Cast, PCMon, Bambu -->
    <div class="card">
      <div class="card-hdr">
        <div class="card-title">桌面伴侣服务（投屏 / 监控 / 拓竹）</div>
      </div>

      <div class="sub-box">
        <div class="row spread">
          <div>
            <strong>USB 副屏投屏</strong>
            <div class="muted mono">{{ state?.cast?.running ? `${state.cast.fps} FPS · ${state.cast.kbps} kbps` : '待机' }}</div>
          </div>
          <button type="button" class="sm" :class="state?.cast?.running ? 'danger' : 'primary'" @click="toggleCast">
            {{ state?.cast?.running ? '停止投屏' : '启动投屏' }}
          </button>
        </div>

        <div class="row spread" style="padding-top:8px;border-top:1px solid var(--border)">
          <div>
            <strong>电脑硬件监控推送</strong>
            <div class="muted mono">{{ state?.pcmon?.running ? `${state.pcmon.hz} Hz · 已推 ${state.pcmon.sent} 帧` : '待机' }}</div>
          </div>
          <button type="button" class="sm" :class="state?.pcmon?.running ? 'danger' : 'primary'" @click="togglePCMon">
            {{ state?.pcmon?.running ? '停止监控' : '启动监控' }}
          </button>
        </div>
      </div>

      <div class="sub-box">
        <div class="row spread">
          <strong>拓竹云端账号（Bambu Panel）</strong>
          <span class="badge" :class="state?.bambu?.logged_in ? 'ok' : ''">{{ state?.bambu?.logged_in ? `UID ${state.bambu.uid}` : '未登录' }}</span>
        </div>
        <div v-if="!state?.bambu?.logged_in" class="row">
          <input v-model="bambuAccount" type="text" placeholder="邮箱/手机号" style="flex:1;min-width:130px" />
          <input v-model="bambuCode" type="text" placeholder="验证码" style="width:92px" />
          <button type="button" class="sm" @click="sendBambuCode">发码</button>
          <button type="button" class="sm primary" @click="loginBambu">登录</button>
        </div>
        <div v-else class="row">
          <button type="button" class="sm" @click="apiPost('/api/bambu/refresh').then(() => emit('refresh'))">刷新打印机</button>
          <button type="button" class="sm danger" @click="apiPost('/api/bambu/logout').then(() => emit('refresh'))">退出登录</button>
        </div>
      </div>
    </div>
  </div>

  <!-- CLI Terminal & Host Logs -->
  <div class="grid-2">
    <div class="card">
      <div class="card-hdr">
        <div class="card-title">实时设备 CLI 终端</div>
        <div class="row">
          <button type="button" class="sm" @click="runCli('info')">info</button>
          <button type="button" class="sm" @click="runCli('ota status')">ota status</button>
          <button type="button" class="sm" @click="runCli('ui theme')">ui theme</button>
          <button type="button" class="sm ghost" @click="cliOutput = ''">清屏</button>
        </div>
      </div>
      <pre class="cli-out" style="min-height:200px;max-height:260px">{{ cliOutput }}</pre>
      <form class="row" @submit.prevent="runCli()">
        <input v-model="cliInput" type="text" placeholder="输入固件 CLI 指令…" style="flex:1" />
        <button type="submit" class="primary">执行</button>
      </form>
    </div>

    <div class="card">
      <div class="card-hdr">
        <div class="card-title">宿主工具日志</div>
        <button type="button" class="sm ghost" @click="apiPost('/api/logs/clear')">清空</button>
      </div>
      <pre class="cli-out" style="min-height:244px;max-height:304px">{{ logs.slice(-120).join('\n') || '暂无日志' }}</pre>
    </div>
  </div>
</template>
