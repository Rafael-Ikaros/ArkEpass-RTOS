<script setup lang="ts">
import { onBeforeUnmount, onMounted, ref, watch } from 'vue';

const props = defineProps<{
  visible: boolean;
  theme: 'rhine' | 'prts';
}>();

const emit = defineEmits<{
  (e: 'done'): void;
}>();

const skipPref = ref(localStorage.getItem('arkepass_ui_skip_intro') === '1');
let timer: number | null = null;

function finish() {
  if (timer !== null) {
    window.clearTimeout(timer);
    timer = null;
  }
  emit('done');
}

function toggleSkipPref() {
  localStorage.setItem('arkepass_ui_skip_intro', skipPref.value ? '1' : '0');
}

function armTimer() {
  if (timer !== null) window.clearTimeout(timer);
  if (props.visible) {
    timer = window.setTimeout(finish, 1800);
  }
}

watch(() => props.visible, armTimer);
onMounted(armTimer);
onBeforeUnmount(() => {
  if (timer !== null) window.clearTimeout(timer);
});
</script>

<template>
  <div v-if="visible" class="splash" :class="theme === 'prts' ? 'mode-prts' : 'mode-rhine'">
    <button type="button" class="splash-skip" @click="finish">SKIP ›</button>

    <div v-if="theme === 'rhine'" class="rhine-box">
      <div class="rhine-bar-top"></div>
      <div class="rhine-hdr">
        <span>HARNESS OS // TOOLBOX</span>
        <span>v1.5.1</span>
      </div>
      <div class="rhine-emblem">
        <svg width="116" height="44" viewBox="0 0 116 44" fill="none" aria-hidden="true">
          <rect x="1" y="1" width="42" height="42" stroke="#14130F" stroke-width="2" />
          <path d="M22 11V33M11 22H33" stroke="#E8722A" stroke-width="3" />
          <line x1="56" y1="6" x2="48" y2="38" stroke="#B8AA95" stroke-width="1.5" />
          <rect x="73" y="1" width="42" height="42" stroke="#14130F" stroke-width="2" />
          <path d="M83 22H105" stroke="#14130F" stroke-width="3" />
        </svg>
      </div>
      <div class="rhine-prog"><div class="rhine-prog-fill"></div></div>
      <div class="rhine-title">WELCOME TO RHINE LAB HARNESS</div>
      <div class="rhine-sub">ARKEPASS RTOS · DEVICE MANAGER</div>
    </div>

    <div v-else class="prts-stage">
      <div class="prts-diamond"></div>
      <div class="prts-wordmark">
        <div class="prts-main">PRTS</div>
        <div class="prts-s1">SYNTHESIZE INFORMATION</div>
        <div class="prts-s2">ANALYSIS OS</div>
        <div class="prts-login">PLEASE LOGIN</div>
        <div class="prts-grant">ACCESS GRANTED</div>
      </div>
    </div>

    <label class="splash-opt">
      <input v-model="skipPref" type="checkbox" @change="toggleSkipPref" />
      <span>不再自动播放开场</span>
    </label>
  </div>
</template>

<style scoped>
.splash {
  position: fixed;
  inset: 0;
  z-index: 9000;
  display: flex;
  flex-direction: column;
  align-items: center;
  justify-content: center;
  user-select: none;
}
.splash-skip {
  position: absolute;
  top: 20px;
  right: 24px;
  font-family: var(--mono);
  font-size: 12px;
  letter-spacing: 0.12em;
  padding: 6px 14px;
  border: 1px solid currentColor;
  background: transparent;
  color: inherit;
}
.splash-opt {
  position: absolute;
  bottom: 22px;
  right: 24px;
  display: inline-flex;
  align-items: center;
  gap: 8px;
  font-size: 12px;
  font-family: var(--mono);
  opacity: 0.78;
  cursor: pointer;
}
.mode-rhine {
  background: #f3ede2;
  color: #14130f;
}
.rhine-box {
  width: min(440px, 88vw);
  border: 1px solid #d4c9b8;
  background: #fbf8f2;
  padding: 26px 26px 22px;
  position: relative;
}
.rhine-bar-top {
  position: absolute;
  top: 0;
  left: 0;
  right: 0;
  height: 4px;
  background: #e8722a;
}
.rhine-hdr {
  display: flex;
  justify-content: space-between;
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: 0.12em;
  color: #5b554b;
  border-bottom: 1px solid #d4c9b8;
  padding-bottom: 10px;
  margin-bottom: 22px;
}
.rhine-emblem {
  display: flex;
  justify-content: center;
  margin: 10px 0 20px;
}
.rhine-prog {
  width: 100%;
  height: 4px;
  background: #e5dccd;
  overflow: hidden;
  margin-bottom: 14px;
}
.rhine-prog-fill {
  height: 100%;
  background: #e8722a;
  animation: rProg 1.6s cubic-bezier(0.22, 0.7, 0.25, 1) forwards;
}
@keyframes rProg {
  from { width: 0; }
  to { width: 100%; }
}
.rhine-title {
  font-family: var(--mono);
  font-size: 13px;
  letter-spacing: 0.16em;
  text-align: center;
  font-weight: 700;
}
.rhine-sub {
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: 0.12em;
  text-align: center;
  color: #5b554b;
  margin-top: 6px;
}
.mode-prts {
  background: #0a0d13;
  color: #e8eef6;
  animation: pBg 1.75s ease forwards;
}
@keyframes pBg {
  0%, 45% { background: #0a0d13; color: #e8eef6; }
  62%, 100% { background: #f6f4ee; color: #14130f; }
}
.prts-stage {
  position: relative;
  min-height: 240px;
  display: flex;
  align-items: center;
  justify-content: center;
}
.prts-diamond {
  position: absolute;
  width: 64px;
  height: 64px;
  border: 2px solid #ffffff;
  animation: pDiam 1.05s cubic-bezier(0.2, 0.85, 0.25, 1) forwards;
}
@keyframes pDiam {
  0% { opacity: 0; transform: rotate(0deg) scale(0.55); }
  30% { opacity: 1; transform: rotate(45deg) scale(1); }
  75% { opacity: 1; transform: rotate(135deg) scale(1.06); }
  100% { opacity: 0; transform: rotate(180deg) scale(1.25); }
}
.prts-wordmark {
  opacity: 0;
  text-align: center;
  animation: pWord 1.75s ease forwards;
}
@keyframes pWord {
  0%, 48% { opacity: 0; transform: translateY(8px); }
  64%, 100% { opacity: 1; transform: translateY(0); }
}
.prts-main {
  font-size: 44px;
  font-weight: 800;
  letter-spacing: 0.08em;
  line-height: 1;
  color: #14130f;
}
.prts-s1 {
  font-size: 11px;
  font-weight: 600;
  letter-spacing: 0.26em;
  color: #4f4b44;
  margin-top: 8px;
}
.prts-s2 {
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: 0.2em;
  color: #777166;
  margin-top: 4px;
}
.prts-login {
  font-family: Georgia, "Times New Roman", serif;
  font-size: 14px;
  letter-spacing: 0.32em;
  color: #14130f;
  margin-top: 22px;
  padding-top: 12px;
  border-top: 1px solid #cfc8ba;
}
.prts-grant {
  font-family: var(--mono);
  font-size: 11px;
  letter-spacing: 0.16em;
  color: #23ade5;
  margin-top: 6px;
}
</style>
