<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, reactive, ref, watch } from 'vue';
import { api, getErrorMessage } from '../api';
import { useBusOperation } from '../composables/useBusOperation';
import { confirmDialog } from '../composables/useConfirm';
import { toast } from '../composables/useToast';
import type { DaliDevice, DeviceNames, GroupAssignments } from '../types';
import AppIcon from './ui/AppIcon.vue';

const props = defineProps<{
  gears: DaliDevice[];
  deviceNames: DeviceNames;
}>();

const emit = defineEmits<{
  dirty: [value: boolean];
}>();

type GroupMatrix = Record<string, boolean[]>;

const busOp = useBusOperation();
const GROUP_IDS = Array.from({ length: 16 }, (_, i) => i);

const mode = ref<'group' | 'device'>('group');
const selectedGroup = ref(0);
const search = ref('');
const loading = ref(true);
const loaded = ref(false);
const loadError = ref('');
const saving = ref(false);

const matrix = ref<GroupMatrix>({});
const pristine = ref<GroupMatrix>({});
let latestAssignments: GroupAssignments = {};

const groupLevels = reactive<Record<number, number>>({});
const lastSentGroupLevels: Record<number, number> = {};
const groupBusy = ref(false);
const groupSliderTimers = new Map<number, ReturnType<typeof setTimeout>>();
let unsubBus: (() => void) | null = null;

const cloneMatrix = (src: GroupMatrix): GroupMatrix => {
  const copy: GroupMatrix = {};
  for (const [k, arr] of Object.entries(src)) {
    copy[k] = [...arr];
  }
  return copy;
};

const buildMatrix = (gears: DaliDevice[], assignments: GroupAssignments): GroupMatrix => {
  const result: GroupMatrix = {};
  for (const g of gears) {
    const bits = Array<boolean>(16).fill(false);
    for (const id of assignments[g.long_address] || []) {
      if (id >= 0 && id < 16) bits[id] = true;
    }
    result[g.long_address] = bits;
  }
  return result;
};

const deviceLabel = (d: DaliDevice): string =>
    props.deviceNames[d.long_address]?.trim() || `Light A${d.short_address}`;

const changedAddrs = computed<string[]>(() => {
  const out: string[] = [];
  for (const d of props.gears) {
    const a = matrix.value[d.long_address];
    const b = pristine.value[d.long_address];
    if (!a || !b) continue;
    for (let i = 0; i < 16; i++) {
      if (a[i] !== b[i]) {
        out.push(d.long_address);
        break;
      }
    }
  }
  return out;
});

const isDirty = computed(() => changedAddrs.value.length > 0);

watch(isDirty, (val) => emit('dirty', val), { immediate: true });

const groupMemberCount = (groupId: number): number => {
  let count = 0;
  for (const d of props.gears) {
    if (matrix.value[d.long_address]?.[groupId]) count++;
  }
  return count;
};

const filteredGears = computed(() => {
  const q = search.value.trim().toLowerCase();
  if (!q) return props.gears;
  return props.gears.filter((d) => {
    const name = (props.deviceNames[d.long_address] || '').toLowerCase();
    return (
        name.includes(q) ||
        `a${d.short_address}`.includes(q) ||
        String(d.short_address) === q ||
        d.long_address.toLowerCase().includes(q)
    );
  });
});

const loadGroups = async (silent = false) => {
  if (!silent) loading.value = true;
  try {
    const res = await api.getDaliGroups();
    latestAssignments = res.data || {};
    const built = buildMatrix(props.gears, latestAssignments);
    matrix.value = built;
    pristine.value = cloneMatrix(built);
    loaded.value = true;
    loadError.value = '';
  } catch (err) {
    const msg = getErrorMessage(err, 'Failed to load groups');
    loadError.value = msg;
    if (!silent) toast.error(msg);
  } finally {
    loading.value = false;
  }
};

watch(
    () => props.gears,
    (list) => {
      if (!loaded.value) return;
      for (const d of list) {
        if (!matrix.value[d.long_address]) {
          const bits = Array<boolean>(16).fill(false);
          for (const id of latestAssignments[d.long_address] || []) {
            if (id >= 0 && id < 16) bits[id] = true;
          }
          matrix.value[d.long_address] = bits;
          pristine.value[d.long_address] = [...bits];
        }
      }
    },
);

const handleSyncFromBus = async () => {
  if (isDirty.value) {
    const ok = await confirmDialog({
      title: 'Sync from bus',
      message: 'Refresh group memberships from ballasts and discard local changes?',
      confirmText: 'Sync',
      danger: true,
    });
    if (!ok) return;
    handleDiscard();
  }
  await busOp.runBusOperation('refreshing_groups', () => api.daliRefreshGroups(), 'Groups synced');
};

const handleDiscard = () => {
  matrix.value = cloneMatrix(pristine.value);
};

const handleSave = async () => {
  if (!isDirty.value || busOp.busy.value) return;
  saving.value = true;

  const batches: GroupAssignments[] = [];
  let currentBatch: GroupAssignments = {};
  let currentSize = 2;

  for (const addr of changedAddrs.value) {
    const groups: number[] = [];
    const bits = matrix.value[addr] || [];
    for (let i = 0; i < 16; i++) {
      if (bits[i]) groups.push(i);
    }
    const entrySize = addr.length + 4 + JSON.stringify(groups).length + 1;
    if (Object.keys(currentBatch).length > 0 && currentSize + entrySize > 1800) {
      batches.push(currentBatch);
      currentBatch = {};
      currentSize = 2;
    }
    currentBatch[addr] = groups;
    currentSize += entrySize;
  }
  if (Object.keys(currentBatch).length > 0) {
    batches.push(currentBatch);
  }

  try {
    for (const batch of batches) {
      await api.saveDaliGroups(batch);
      for (const [addr, groups] of Object.entries(batch)) {
        latestAssignments[addr] = groups;
        const savedBits = Array<boolean>(16).fill(false);
        for (const id of groups) {
          if (id >= 0 && id < 16) savedBits[id] = true;
        }
        pristine.value[addr] = savedBits;
      }
    }
    toast.success('Groups saved');
  } catch (err) {
    toast.error(getErrorMessage(err, 'Failed to save groups'));
  } finally {
    saving.value = false;
  }
};

const selectedGroupDirty = computed(() =>
    props.gears.some(
        (d) =>
            Boolean(matrix.value[d.long_address]?.[selectedGroup.value]) !==
            Boolean(pristine.value[d.long_address]?.[selectedGroup.value]),
    ),
);

const groupTestDisabled = computed(
    () => groupBusy.value || busOp.busy.value || saving.value || selectedGroupDirty.value,
);

const currentGroupLevel = computed<number | null>(() =>
    selectedGroup.value in groupLevels ? groupLevels[selectedGroup.value] : null,
);

const cancelGroupSliderTimer = (gid: number) => {
  const timer = groupSliderTimers.get(gid);
  if (timer) {
    clearTimeout(timer);
    groupSliderTimers.delete(gid);
  }
};

const clearAllGroupSliderTimers = () => {
  for (const timer of groupSliderTimers.values()) clearTimeout(timer);
  groupSliderTimers.clear();
};

const setGroupState = async (state: 'ON' | 'OFF') => {
  if (groupTestDisabled.value) return;
  const gid = selectedGroup.value;
  cancelGroupSliderTimer(gid);
  delete lastSentGroupLevels[gid];
  groupBusy.value = true;
  try {
    const res = await api.controlGroup(gid, undefined, state);
    groupLevels[gid] = res.data.level;
    lastSentGroupLevels[gid] = res.data.level;
  } catch (err) {
    toast.error(getErrorMessage(err, 'Group command failed'));
  } finally {
    groupBusy.value = false;
  }
};

const sendGroupLevel = async (gid: number, level: number) => {
  lastSentGroupLevels[gid] = level;
  try {
    const res = await api.controlGroup(gid, level);
    if (lastSentGroupLevels[gid] === level && groupLevels[gid] === level) {
      groupLevels[gid] = res.data.level;
    }
  } catch (err) {
    if (lastSentGroupLevels[gid] === level) {
      delete lastSentGroupLevels[gid];
      toast.error(getErrorMessage(err, 'Group command failed'));
    }
  }
};

const onGroupSliderInput = (e: Event) => {
  const gid = selectedGroup.value;
  const val = Number((e.target as HTMLInputElement).value);
  groupLevels[gid] = val;
  cancelGroupSliderTimer(gid);
  groupSliderTimers.set(
      gid,
      setTimeout(() => {
        groupSliderTimers.delete(gid);
        void sendGroupLevel(gid, val);
      }, 180),
  );
};

const onGroupSliderChange = (e: Event) => {
  const gid = selectedGroup.value;
  const val = Number((e.target as HTMLInputElement).value);
  const hadPending = groupSliderTimers.has(gid);
  if (hadPending) {
    cancelGroupSliderTimer(gid);
  }
  if (!hadPending && lastSentGroupLevels[gid] === val) return;
  groupLevels[gid] = val;
  void sendGroupLevel(gid, val);
};

onMounted(() => {
  void loadGroups();
  unsubBus = busOp.onBusOperationComplete(() => {
    if (!isDirty.value) void loadGroups(true);
  });
});

onUnmounted(() => {
  if (unsubBus) unsubBus();
  clearAllGroupSliderTimers();
  emit('dirty', false);
});
</script>

<template>
  <div class="groups-wrap">
    <div class="toolbar">
      <div class="segmented">
        <button type="button" class="segmented-btn" :class="{ active: mode === 'group' }" @click="mode = 'group'">
          By Group
        </button>
        <button type="button" class="segmented-btn" :class="{ active: mode === 'device' }" @click="mode = 'device'">
          By Device
        </button>
      </div>

      <div class="search-wrap">
        <AppIcon name="search" :size="14" class="search-icon" />
        <input v-model="search" type="text" class="input input-sm search-input" placeholder="Filter lights…" />
      </div>

      <button type="button" class="btn btn-sm" :disabled="busOp.busy.value || saving" @click="handleSyncFromBus">
        <AppIcon name="refresh" :size="13" :class="{ spin: busOp.status.value === 'refreshing_groups' }" />
        <span>Sync from bus</span>
      </button>
    </div>

    <div v-if="loadError && loaded" class="banner banner-danger">
      <span>{{ loadError }}</span>
      <button type="button" class="btn btn-sm" :disabled="loading" @click="loadGroups()">Retry</button>
    </div>

    <div v-if="loading && !loaded" class="panel empty">
      <AppIcon name="refresh" :size="18" class="spin" />
    </div>

    <div v-else-if="loadError && !loaded" class="panel panel-pad">
      <div class="banner banner-danger">
        <span>{{ loadError }}</span>
        <button type="button" class="btn btn-sm" @click="loadGroups()">Retry</button>
      </div>
    </div>

    <div v-else-if="mode === 'group'" class="by-group-layout">
      <div class="panel group-list">
        <button
            v-for="gid in GROUP_IDS"
            :key="gid"
            type="button"
            class="group-pill"
            :class="{ active: selectedGroup === gid, filled: groupMemberCount(gid) > 0 }"
            @click="selectedGroup = gid"
        >
          <span class="mono">G{{ gid }}</span>
          <span v-if="groupMemberCount(gid) > 0" class="pill-count mono">{{ groupMemberCount(gid) }}</span>
        </button>
      </div>

      <div class="panel">
        <div class="panel-header group-head">
          <div class="row">
            <h3>Group {{ selectedGroup }}</h3>
            <span class="badge mono">{{ groupMemberCount(selectedGroup) }}</span>
          </div>

          <div class="group-test">
            <span v-if="selectedGroupDirty" class="hint">Save to test</span>
            <button type="button" class="btn btn-sm" :disabled="groupTestDisabled" @click="setGroupState('OFF')">
              OFF
            </button>
            <button
                type="button"
                class="btn btn-sm"
                :class="currentGroupLevel !== null && currentGroupLevel > 0 ? 'btn-primary' : ''"
                :disabled="groupTestDisabled"
                @click="setGroupState('ON')"
            >
              ON
            </button>
            <div class="group-slider">
              <input
                  type="range"
                  class="slider"
                  min="0"
                  max="254"
                  step="1"
                  :value="currentGroupLevel ?? 0"
                  :style="{ '--pct': `${((currentGroupLevel ?? 0) / 254) * 100}%` }"
                  :disabled="groupTestDisabled"
                  :aria-label="`Group ${selectedGroup} brightness`"
                  @input="onGroupSliderInput"
                  @change="onGroupSliderChange"
              />
              <span class="level-val mono">{{ currentGroupLevel === null ? '—' : currentGroupLevel }}</span>
            </div>
          </div>
        </div>

        <div v-if="filteredGears.length === 0" class="empty">No matching lights.</div>

        <label
            v-for="d in filteredGears"
            :key="d.long_address"
            class="list-row member-row"
        >
          <input
              v-if="matrix[d.long_address]"
              v-model="matrix[d.long_address][selectedGroup]"
              type="checkbox"
              class="member-check"
              :disabled="saving || busOp.busy.value"
          />
          <div class="member-info">
            <span class="member-name">{{ deviceLabel(d) }}</span>
            <span class="hint mono">A{{ d.short_address }} · {{ d.long_address }}</span>
          </div>
        </label>
      </div>
    </div>

    <div v-else class="panel">
      <div v-if="filteredGears.length === 0" class="empty">No matching lights.</div>

      <div v-for="d in filteredGears" :key="d.long_address" class="list-row matrix-row">
        <div class="matrix-ident">
          <span class="member-name">{{ deviceLabel(d) }}</span>
          <span class="hint mono">A{{ d.short_address }} · {{ d.long_address }}</span>
        </div>

        <div v-if="matrix[d.long_address]" class="chip-grid">
          <label
              v-for="gid in GROUP_IDS"
              :key="gid"
              class="chip mono"
              :class="{ active: matrix[d.long_address][gid], disabled: saving || busOp.busy.value }"
          >
            <input
                v-model="matrix[d.long_address][gid]"
                type="checkbox"
                class="sr-only"
                :disabled="saving || busOp.busy.value"
                :aria-label="`${deviceLabel(d)} Group ${gid}`"
            />
            <span>{{ gid }}</span>
          </label>
        </div>
      </div>
    </div>

    <div v-if="isDirty" class="save-dock">
      <span class="secondary-text">
        {{ changedAddrs.length }} {{ changedAddrs.length === 1 ? 'device' : 'devices' }} modified
      </span>
      <div class="row">
        <button type="button" class="btn btn-sm" :disabled="saving" @click="handleDiscard">
          Discard
        </button>
        <button type="button" class="btn btn-primary btn-sm" :disabled="saving || busOp.busy.value" @click="handleSave">
          <AppIcon v-if="saving" name="refresh" :size="13" class="spin" />
          <span>{{ saving ? 'Saving…' : 'Save' }}</span>
        </button>
      </div>
    </div>
  </div>
</template>

<style scoped>
.groups-wrap {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.toolbar {
  display: flex;
  align-items: center;
  gap: 10px;
  flex-wrap: wrap;
}

.search-wrap {
  position: relative;
  flex: 1 1 180px;
  max-width: 260px;
  margin-right: auto;
}

.search-icon {
  position: absolute;
  left: 9px;
  top: 50%;
  transform: translateY(-50%);
  color: var(--text-muted);
  pointer-events: none;
}

.search-input {
  padding-left: 30px;
}

.by-group-layout {
  display: grid;
  grid-template-columns: 204px minmax(0, 1fr);
  gap: 12px;
  align-items: start;
}

.group-list {
  padding: 6px;
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 4px;
}

.group-pill {
  display: flex;
  align-items: center;
  justify-content: space-between;
  padding: 8px 10px;
  border: 1px solid transparent;
  border-radius: var(--radius-sm);
  background: transparent;
  color: var(--text-muted);
  font-size: 0.8125rem;
  font-weight: 500;
  cursor: pointer;
  transition: background var(--ease), color var(--ease), border-color var(--ease);
}

.group-pill.filled {
  color: var(--text);
}

.group-pill:hover {
  background: var(--bg-subtle);
}

.group-pill.active {
  background: var(--accent-soft);
  border-color: var(--accent);
  color: var(--accent-text);
}

.group-pill:focus-visible {
  outline: none;
  box-shadow: 0 0 0 2px var(--ring);
}

.pill-count {
  font-size: 0.6875rem;
  opacity: 0.8;
}

.group-head {
  flex-wrap: wrap;
}

.group-test {
  display: flex;
  align-items: center;
  gap: 6px;
}

.group-slider {
  display: flex;
  align-items: center;
  gap: 6px;
  width: 150px;
}

.level-val {
  font-size: 0.8125rem;
  color: var(--text-secondary);
  width: 3ch;
  text-align: right;
}

.member-row {
  display: flex;
  align-items: center;
  gap: 12px;
  cursor: pointer;
  transition: background var(--ease);
}

.member-row:hover {
  background: var(--bg-subtle);
}

.member-check {
  width: 16px;
  height: 16px;
  accent-color: var(--accent);
  margin: 0;
  cursor: pointer;
}

.member-info {
  display: flex;
  align-items: baseline;
  justify-content: space-between;
  gap: 10px;
  flex: 1 1 auto;
  min-width: 0;
  flex-wrap: wrap;
}

.member-name {
  font-weight: 500;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.matrix-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 14px;
}

.matrix-ident {
  display: flex;
  flex-direction: column;
  gap: 2px;
  min-width: 0;
  flex: 1 1 160px;
  overflow: hidden;
}

.chip-grid {
  display: grid;
  grid-template-columns: repeat(16, 32px);
  gap: 4px;
  flex-shrink: 0;
}

.chip {
  height: 30px;
  display: inline-flex;
  align-items: center;
  justify-content: center;
  border-radius: var(--radius-sm);
  border: 1px solid var(--border);
  background: var(--bg-subtle);
  color: var(--text-muted);
  font-size: 0.8125rem;
  font-weight: 500;
  cursor: pointer;
  user-select: none;
  transition: background var(--ease), color var(--ease), border-color var(--ease);
}

.chip:hover {
  border-color: var(--border-strong);
  color: var(--text);
}

.chip.active {
  background: var(--accent);
  border-color: var(--accent);
  color: var(--accent-fg);
}

.chip:focus-within {
  box-shadow: 0 0 0 3px var(--ring);
}

.chip.disabled {
  opacity: 0.5;
  cursor: not-allowed;
}

.save-dock {
  position: sticky;
  bottom: 12px;
  z-index: 20;
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
  padding: 10px 14px;
  background: var(--bg-elevated);
  border: 1px solid var(--border-strong);
  border-radius: var(--radius-lg);
  box-shadow: var(--shadow-md);
  font-size: 0.875rem;
}

@media (max-width: 920px) {
  .matrix-row {
    flex-direction: column;
    align-items: stretch;
  }

  .chip-grid {
    grid-template-columns: repeat(8, minmax(0, 1fr));
  }
}

@media (max-width: 680px) {
  .search-wrap {
    max-width: none;
    flex-basis: 100%;
    margin-right: 0;
  }

  .by-group-layout {
    grid-template-columns: 1fr;
  }

  .group-list {
    grid-template-columns: repeat(4, minmax(0, 1fr));
  }

  .group-test {
    width: 100%;
  }

  .group-slider {
    flex: 1 1 auto;
    width: auto;
  }

  .save-dock {
    bottom: calc(var(--bottom-nav-h) + env(safe-area-inset-bottom) + 10px);
  }
}
</style>