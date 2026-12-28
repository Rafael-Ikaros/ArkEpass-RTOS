<script setup lang="ts">
import { computed, ref, watch } from 'vue';
import type { AppStateResponse } from '../api/client';
import OperatorsView from './OperatorsView.vue';
import AppsView from './AppsView.vue';

export type AssetsSubTab = 'operators' | 'apps';

const props = withDefaults(
  defineProps<{
    state: AppStateResponse | null;
    initialSubTab?: AssetsSubTab;
  }>(),
  {
    initialSubTab: 'operators',
  }
);

const emit = defineEmits<{
  (e: 'toast', msg: string): void;
  (e: 'refresh'): void;
  (e: 'update:subTab', sub: AssetsSubTab): void;
}>();

const subTab = ref<AssetsSubTab>(props.initialSubTab);

watch(
  () => props.initialSubTab,
  (next) => {
    if (next && next !== subTab.value) {
      subTab.value = next;
    }
  }
);

function selectSubTab(next: AssetsSubTab) {
  subTab.value = next;
  emit('update:subTab', next);
}

const appCount = computed(() => props.state?.apps?.catalog?.length || 0);
</script>

<template>
  <div class="assets-view">
    <div class="assets-bar">
      <div class="seg assets-seg" role="tablist" aria-label="素材分类">
        <button
          type="button"
          role="tab"
          :aria-selected="subTab === 'operators'"
          :class="{ active: subTab === 'operators' }"
          @click="selectSubTab('operators')"
        >
          <span>干员素材</span>
        </button>
        <button
          type="button"
          role="tab"
          :aria-selected="subTab === 'apps'"
          :class="{ active: subTab === 'apps' }"
          @click="selectSubTab('apps')"
        >
          <span>第三方应用</span>
          <span v-if="appCount > 0" class="assets-count">{{ appCount }}</span>
        </button>
      </div>
    </div>

    <OperatorsView
      v-if="subTab === 'operators'"
      :state="state"
      @toast="(msg) => emit('toast', msg)"
      @refresh="emit('refresh')"
    />
    <AppsView
      v-else
      :state="state"
      @toast="(msg) => emit('toast', msg)"
      @refresh="emit('refresh')"
    />
  </div>
</template>

<style scoped>
.assets-view {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.assets-bar {
  display: flex;
  align-items: center;
  justify-content: flex-start;
}

.assets-seg {
  display: inline-grid;
  grid-template-columns: repeat(2, minmax(128px, 1fr));
  width: auto;
}

.assets-seg button {
  justify-content: center;
  gap: 6px;
  padding: 7px 16px;
  font-weight: 600;
}

.assets-count {
  font-family: var(--mono);
  font-size: 11px;
  padding: 0 5px;
  border: 1px solid currentColor;
  opacity: 0.85;
  line-height: 1.4;
}

@media (max-width: 899px) {
  .assets-seg {
    display: grid;
    width: 100%;
    grid-template-columns: repeat(2, minmax(0, 1fr));
  }
}
</style>
