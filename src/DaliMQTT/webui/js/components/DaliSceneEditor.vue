<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, ref, watch } from 'vue';
import { api, getErrorMessage } from '../api';
import { useBusOperation } from '../composables/useBusOperation';
import { confirmDialog } from '../composables/useConfirm';
import { toast } from '../composables/useToast';
import type { DaliDevice, DeviceNames } from '../types';
import AppIcon from './ui/AppIcon.vue';

const props = defineProps<{
  gears: DaliDevice[];
  deviceNames: DeviceNames;
}>();

const emit = defineEmits<{
  dirty: [value: boolean];
}>();

const busOp = useBusOperation();
const SCENE_IDS = Array.from({ length: 16 }, (_, i) => i);

const selectedScene = ref(0);
const levels = ref<Record<string, number>>({});
const pristine = ref<Record<string, number>>({});
const loading = ref(true);
const loaded = ref(false);
const loadError = ref('');
const saving = ref(false);
let loadSeq = 0;
let unsubBus: (() => void) | null = null;

const deviceLabel = (d: DaliDevice): string =>
    props.deviceNames[d.long_address]?.trim() || `Light A${d.short_address}`;

const isDirty = computed(() =>
    loaded.value &&
    props.gears.some((d) => (levels.value[d.long_address] ?? 255) !== (pristine.value[d.long_address] ?? 255)),
);

watch(isDirty, (val) => emit('dirty', val), { immediate: true });

const loadScene = async (sceneId: number) => {
  const seq = ++loadSeq;
  loading.value = true;
  loaded.value = false;
  loadError.value = '';
  try {
    const res = await api.getDaliScene(sceneId);
    if (seq !== loadSeq) return;

    const map: Record<string, number> = {};
    for (const d of props.gears) {
      map[d.long_address] = 255;
    }
    if (res.data?.levels) {
      for (const [addr, val] of Object.entries(res.data.levels)) {
        map[addr] = Number(val);
      }
    }
    levels.value = map;
    pristine.value = { ...map };
    loaded.value = true;
  } catch (err) {
    if (seq !== loadSeq) return;
    levels.value = {};
    pristine.value = {};
    const msg = getErrorMessage(err, `Failed to load Scene ${sceneId}`);
    loadError.value = msg;
    toast.error(msg);
  } finally {
    if (seq === loadSeq) loading.value = false;
  }
};

const selectScene = async (nextId: number) => {
  if (nextId === selectedScene.value) return;
  if (isDirty.value) {
    const ok = await confirmDialog({
      title: 'Unsaved scene',
      message: `Discard changes to Scene ${selectedScene.value}?`,
      confirmText: 'Discard',
      danger: true,
    });
    if (!ok) return;
  }
  selectedScene.value = nextId;
  levels.value = {};
  pristine.value = {};
  loaded.value = false;
  loadError.value = '';
  if (!busOp.busy.value) {
    void loadScene(nextId);
  }
};

const setAll = (lvl: number) => {
  const next: Record<string, number> = { ...levels.value };
  for (const d of props.gears) {
    next[d.long_address] = lvl;
  }
  levels.value = next;
};

const toggleMember = (addr: string, include: boolean) => {
  levels.value[addr] = include ? 254 : 255;
};

const handleDiscard = () => {
  levels.value = { ...pristine.value };
};

const handleSave = async () => {
  if (!loaded.value || loading.value || busOp.busy.value) return;
  saving.value = true;
  try {
    await api.saveDaliScene({
      scene_id: selectedScene.value,
      levels: levels.value,
    });
    pristine.value = { ...levels.value };
    toast.success(`Scene ${selectedScene.value} saved`);
  } catch (err) {
    toast.error(getErrorMessage(err, 'Failed to save scene'));
  } finally {
    saving.value = false;
  }
};

watch(
    () => busOp.busy.value,
    (busy) => {
      if (!busy && !loaded.value && !loading.value && !loadError.value) {
        void loadScene(selectedScene.value);
      }
    },
);

onMounted(() => {
  if (busOp.busy.value) {
    loading.value = false;
  } else {
    void loadScene(selectedScene.value);
  }
  unsubBus = busOp.onBusOperationComplete(() => {
    if (!isDirty.value && !saving.value) {
      void loadScene(selectedScene.value);
    }
  });
});
onUnmounted(() => {
  loadSeq++;
  if (unsubBus) unsubBus();
  emit('dirty', false);
});
</script>

<template>
  <div class="scene-wrap">
    <div class="panel scene-picker">
      <button
          v-for="id in SCENE_IDS"
          :key="id"
          type="button"
          class="scene-pill mono"
          :class="{ active: selectedScene === id }"
          :disabled="loading || saving || busOp.busy.value"
          @click="selectScene(id)"
      >
        S{{ id }}
      </button>
    </div>

    <div class="panel">
      <div class="panel-header scene-head">
        <div class="row">
          <h3>Scene {{ selectedScene }}</h3>
          <AppIcon v-if="loading" name="refresh" :size="14" class="spin muted" />
        </div>

        <div class="row-wrap">
          <button type="button" class="btn btn-sm" :disabled="!loaded || loading || saving || busOp.busy.value" @click="setAll(254)">100%</button>
          <button type="button" class="btn btn-sm" :disabled="!loaded || loading || saving || busOp.busy.value" @click="setAll(127)">50%</button>
          <button type="button" class="btn btn-sm" :disabled="!loaded || loading || saving || busOp.busy.value" @click="setAll(0)">OFF</button>
          <button type="button" class="btn btn-ghost btn-sm" :disabled="!loaded || loading || saving || busOp.busy.value" @click="setAll(255)">Exclude all</button>
        </div>
      </div>

      <div v-if="busOp.busy.value" class="empty">
        <div class="row" style="justify-content: center;">
          <span class="dot dot-accent dot-pulse" />
          <span>{{ busOp.label.value }}</span>
        </div>
      </div>

      <div v-else-if="loadError" class="panel-pad">
        <div class="banner banner-danger">
          <span>{{ loadError }}</span>
          <button type="button" class="btn btn-sm" @click="loadScene(selectedScene)">Retry</button>
        </div>
      </div>

      <div v-else-if="!loaded" class="empty">
        <AppIcon name="refresh" :size="18" class="spin" />
      </div>

      <div v-else :class="{ 'list-dim': loading }">
        <div v-for="d in props.gears" :key="d.long_address" class="list-row scene-row">
          <div class="scene-ident">
            <span class="scene-name">{{ deviceLabel(d) }}</span>
            <span class="hint mono">A{{ d.short_address }} · {{ d.long_address }}</span>
          </div>

          <div class="scene-controls">
            <label class="switch">
              <input
                  type="checkbox"
                  :checked="(levels[d.long_address] ?? 255) !== 255"
                  :aria-label="`Include ${deviceLabel(d)} in Scene ${selectedScene}`"
                  :disabled="loading || saving"
                  @change="toggleMember(d.long_address, ($event.target as HTMLInputElement).checked)"
              />
            </label>

            <input
                type="range"
                class="slider"
                min="0"
                max="254"
                step="1"
                :disabled="loading || saving || (levels[d.long_address] ?? 255) === 255"
                :value="(levels[d.long_address] ?? 255) === 255 ? 0 : levels[d.long_address]"
                :style="{ '--pct': `${(levels[d.long_address] ?? 255) === 255 ? 0 : ((levels[d.long_address] ?? 0) / 254) * 100}%` }"
                :aria-label="`Scene ${selectedScene} level for ${deviceLabel(d)}`"
                @input="levels[d.long_address] = Number(($event.target as HTMLInputElement).value)"
            />

            <span class="lvl-val mono" :class="{ muted: (levels[d.long_address] ?? 255) === 255 }">
              {{ (levels[d.long_address] ?? 255) === 255 ? 'MASK' : levels[d.long_address] }}
            </span>
          </div>
        </div>
      </div>

      <div class="panel-footer">
        <button v-if="isDirty" type="button" class="btn btn-sm" :disabled="saving" @click="handleDiscard">
          Discard
        </button>
        <button type="button" class="btn btn-primary btn-sm" :disabled="!loaded || loading || saving || busOp.busy.value || !isDirty" @click="handleSave">
          <AppIcon v-if="saving" name="refresh" :size="13" class="spin" />
          <span>{{ saving ? 'Saving…' : `Save Scene ${selectedScene}` }}</span>
        </button>
      </div>
    </div>
  </div>
</template>

<style scoped>
.scene-wrap {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.scene-picker {
  padding: 6px;
  display: grid;
  grid-template-columns: repeat(16, minmax(0, 1fr));
  gap: 4px;
}

.scene-pill {
  height: 34px;
  border: 1px solid transparent;
  border-radius: var(--radius-sm);
  background: transparent;
  color: var(--text-secondary);
  font-size: 0.8125rem;
  font-weight: 500;
  cursor: pointer;
  transition: background var(--ease), color var(--ease), border-color var(--ease);
}

.scene-pill:hover:not(:disabled) {
  background: var(--bg-subtle);
  color: var(--text);
}

.scene-pill.active {
  background: var(--accent-soft);
  border-color: var(--accent);
  color: var(--accent-text);
}

.scene-pill:focus-visible {
  outline: none;
  box-shadow: 0 0 0 2px var(--ring);
}

.scene-head {
  flex-wrap: wrap;
}

.list-dim {
  opacity: 0.55;
  pointer-events: none;
}

.scene-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 14px;
}

.scene-ident {
  display: flex;
  flex-direction: column;
  gap: 2px;
  min-width: 0;
  flex: 1 1 auto;
}

.scene-name {
  font-weight: 500;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.scene-controls {
  display: flex;
  align-items: center;
  gap: 10px;
  width: 290px;
  flex-shrink: 0;
}

.lvl-val {
  font-size: 0.8125rem;
  width: 4ch;
  text-align: right;
  flex-shrink: 0;
}

@media (max-width: 780px) {
  .scene-picker {
    grid-template-columns: repeat(8, minmax(0, 1fr));
  }
}

@media (max-width: 640px) {
  .scene-row {
    flex-direction: column;
    align-items: stretch;
    gap: 8px;
  }

  .scene-controls {
    width: 100%;
  }
}
</style>