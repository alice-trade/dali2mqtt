<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, nextTick, onMounted, onUnmounted, reactive, ref, watch } from 'vue';
import { api, getErrorMessage } from '../api';
import { useBusOperation } from '../composables/useBusOperation';
import { confirmDialog } from '../composables/useConfirm';
import { toast } from '../composables/useToast';
import type { DaliDevice, DeviceNames } from '../types';
import { utf8Bytes } from '../validation';
import AppIcon from './ui/AppIcon.vue';

type DeviceFilter = 'all' | 'gear' | 'input' | 'issues';

const props = withDefaults(defineProps<{
  initialFilter?: DeviceFilter;
}>(), {
  initialFilter: 'all',
});

const busOp = useBusOperation();

const devices = ref<DaliDevice[]>([]);
const deviceNames = ref<DeviceNames>({});
const loading = ref(true);
const loadError = ref('');
const search = ref('');
const filter = ref<DeviceFilter>(props.initialFilter);

const menuOpen = ref(false);
const menuRef = ref<HTMLElement | null>(null);

const expanded = reactive<Record<string, boolean>>({});
const busyAddr = reactive<Record<string, boolean>>({});
const removingAddr = ref<string | null>(null);
const blinkingAddr = ref<string | null>(null);
const draftLevels = reactive<Record<string, number>>({});

const editingAddr = ref<string | null>(null);
const editingName = ref('');
const savingName = ref(false);
let activeEditInput: HTMLInputElement | null = null;

const sliderTimers = new Map<string, ReturnType<typeof setTimeout>>();
const lastSentLevels: Record<string, number> = {};
let unsubBus: (() => void) | null = null;
let isMounted = true;

watch(
    () => props.initialFilter,
    (val) => {
      filter.value = val;
    },
);

const gears = computed(() => devices.value.filter((d) => d.type === 'gear'));
const inputs = computed(() => devices.value.filter((d) => d.type === 'input'));
const issuesCount = computed(() =>
    devices.value.filter((d) => !d.available || Boolean(d.lamp_failure)).length,
);

const displayName = (d: DaliDevice): string => {
  const custom = deviceNames.value[d.long_address]?.trim();
  if (custom) return custom;
  return d.type === 'gear' ? `Light A${d.short_address}` : `Input A${d.short_address}`;
};

const deviceTypeTag = (d: DaliDevice): string => {
  if (d.type === 'input') return 'Input';
  if (d.dt === 6) return 'DT6';
  if (d.dt === 8) {
    const modes: string[] = [];
    if (d.supports_tc) modes.push('CCT');
    if (d.supports_rgb) modes.push('RGB');
    return modes.length ? `DT8 ${modes.join('/')}` : 'DT8';
  }
  return d.dt !== null && d.dt !== undefined ? `DT${d.dt}` : 'Gear';
};

const formatDaliLevel = (val?: number): string => {
  if (val === undefined || val === null) return '—';
  return val >= 255 ? 'MASK' : String(val);
};

const filteredDevices = computed(() => {
  const q = search.value.trim().toLowerCase();
  return devices.value.filter((d) => {
    if (filter.value === 'gear' && d.type !== 'gear') return false;
    if (filter.value === 'input' && d.type !== 'input') return false;
    if (filter.value === 'issues' && d.available && !d.lamp_failure) return false;

    if (!q) return true;
    const name = (deviceNames.value[d.long_address] || '').toLowerCase();
    const shortTag = `a${d.short_address}`;
    return (
        name.includes(q) ||
        shortTag.includes(q) ||
        String(d.short_address) === q ||
        d.long_address.toLowerCase().includes(q) ||
        (d.gtin ? d.gtin.toLowerCase().includes(q) : false)
    );
  });
});

const visibleGears = computed(() => filteredDevices.value.filter((d) => d.type === 'gear'));
const visibleInputs = computed(() => filteredDevices.value.filter((d) => d.type === 'input'));

const getLevel = (d: DaliDevice): number => {
  if (d.long_address in draftLevels) return draftLevels[d.long_address];
  return d.level ?? 0;
};

const loadData = async (silent = false) => {
  if (!silent) loading.value = true;
  try {
    const [devRes, namesRes] = await Promise.all([api.getDaliDevices(), api.getDaliNames()]);
    const list = [...devRes.data].sort((a, b) => a.short_address - b.short_address);
    devices.value = list;
    deviceNames.value = namesRes.data || {};
    loadError.value = '';
    for (const d of list) {
      if (d.type === 'gear' && !sliderTimers.has(d.long_address)) {
        delete draftLevels[d.long_address];
        delete lastSentLevels[d.long_address];
      }
    }
  } catch (err) {
    const msg = getErrorMessage(err, 'Failed to load devices');
    loadError.value = msg;
    if (!silent) toast.error(msg);
  } finally {
    loading.value = false;
  }
};


const handleScan = async () => {
  menuOpen.value = false;
  await busOp.runBusOperation('scanning', () => api.daliScan(), 'Bus scan complete');
};

const handleCommissionGears = async () => {
  menuOpen.value = false;
  const ok = await confirmDialog({
    title: 'Commission luminaires',
    message: 'Discover unaddressed control gear and assign free short addresses?',
    confirmText: 'Start',
  });
  if (!ok) return;
  await busOp.runBusOperation('initializing', () => api.daliInitialize(), 'Luminaire commissioning complete');
};

const handleCommissionInputs = async () => {
  menuOpen.value = false;
  const ok = await confirmDialog({
    title: 'Commission input devices',
    message: 'Discover unaddressed 24-bit sensors and switches on the bus?',
    confirmText: 'Start',
  });
  if (!ok) return;
  await busOp.runBusOperation(
      'initializing',
      () => api.daliInitializeControlDevices(),
      'Input commissioning complete',
  );
};

const setEditInput = (el: unknown) => {
  activeEditInput = el instanceof HTMLInputElement ? el : null;
};

const startEdit = async (d: DaliDevice) => {
  editingAddr.value = d.long_address;
  editingName.value = deviceNames.value[d.long_address] || '';
  await nextTick();
  activeEditInput?.focus();
  activeEditInput?.select();
};

const cancelEdit = () => {
  editingAddr.value = null;
  editingName.value = '';
};

const saveEdit = async (addr: string) => {
  if (savingName.value || removingAddr.value) return;
  const trimmed = editingName.value.trim();
  const prev = (deviceNames.value[addr] || '').trim();
  if (trimmed === prev) {
    cancelEdit();
    return;
  }

  const cleaned: DeviceNames = {};
  for (const [k, v] of Object.entries(deviceNames.value)) {
    const val = v.trim();
    if (val) cleaned[k] = val;
  }
  if (trimmed) {
    cleaned[addr] = trimmed;
  } else {
    delete cleaned[addr];
  }

  if (utf8Bytes(JSON.stringify(cleaned)) > 3071) {
    toast.error('Device names storage limit exceeded');
    return;
  }

  savingName.value = true;
  try {
    await api.saveDaliNames(cleaned);
    deviceNames.value = cleaned;
    cancelEdit();
    toast.success('Name saved');
  } catch (err) {
    toast.error(getErrorMessage(err, 'Failed to save name'));
  } finally {
    savingName.value = false;
  }
};

const cancelSliderTimer = (addr: string) => {
  const existing = sliderTimers.get(addr);
  if (existing) {
    clearTimeout(existing);
    sliderTimers.delete(addr);
  }
};

const togglePower = async (d: DaliDevice) => {
  const addr = d.long_address;
  cancelSliderTimer(addr);
  const current = getLevel(d);
  const nextState = current > 0 ? 'OFF' : 'ON';
  delete lastSentLevels[addr];

  busyAddr[addr] = true;
  try {
    const res = await api.controlDevice(addr, undefined, nextState);
    d.level = res.data.level;
    delete draftLevels[addr];
    lastSentLevels[addr] = res.data.level;
  } catch (err) {
    delete draftLevels[addr];
    toast.error(getErrorMessage(err, 'Command failed'));
  } finally {
    busyAddr[addr] = false;
  }
};

const sendLevel = async (d: DaliDevice, level: number) => {
  const addr = d.long_address;
  lastSentLevels[addr] = level;
  try {
    const res = await api.controlDevice(addr, level);
    if (lastSentLevels[addr] === level) {
      d.level = res.data.level;
    }
    if (draftLevels[addr] === level) {
      delete draftLevels[addr];
    }
  } catch (err) {
    if (draftLevels[addr] === level) {
      delete draftLevels[addr];
    }
    if (lastSentLevels[addr] === level) {
      delete lastSentLevels[addr];
      toast.error(getErrorMessage(err, 'Failed to set brightness'));
    }
  }
};

const onSliderInput = (d: DaliDevice, event: Event) => {
  const val = Number((event.target as HTMLInputElement).value);
  const addr = d.long_address;
  draftLevels[addr] = val;

  const existing = sliderTimers.get(addr);
  if (existing) clearTimeout(existing);
  sliderTimers.set(
      addr,
      setTimeout(() => {
        sliderTimers.delete(addr);
        void sendLevel(d, val);
      }, 180),
  );
};

const onSliderChange = (d: DaliDevice, event: Event) => {
  const val = Number((event.target as HTMLInputElement).value);
  const addr = d.long_address;
  const existing = sliderTimers.get(addr);
  if (existing) {
    clearTimeout(existing);
    sliderTimers.delete(addr);
  }
  if (lastSentLevels[addr] === val && !existing) {
    delete draftLevels[addr];
    return;
  }
  draftLevels[addr] = val;
  void sendLevel(d, val);
};

const blinkDevice = async (d: DaliDevice) => {
  const addr = d.long_address;
  if (blinkingAddr.value) return;

  cancelSliderTimer(addr);
  const prevLevel = getLevel(d);
  const pulseLevel = prevLevel > 127 ? 0 : 254;
  blinkingAddr.value = addr;

  try {
    await api.controlDevice(addr, pulseLevel);
    await new Promise<void>((resolve) => setTimeout(resolve, 550));
    if (prevLevel === 0) {
      await api.controlDevice(addr, undefined, 'OFF');
    } else {
      await api.controlDevice(addr, prevLevel);
    }
  } catch (err) {
    if (isMounted) {
      toast.error(getErrorMessage(err, 'Blink failed'));
    }
  } finally {
    if (isMounted) {
      blinkingAddr.value = null;
    }
  }
};

const removeDevice = async (d: DaliDevice) => {
  const addr = d.long_address;
  if (removingAddr.value || savingName.value || busOp.busy.value) return;

  const ok = await confirmDialog({
    title: 'Remove device',
    message: `Remove "${displayName(d)}" (${addr}) from the registry? If it is still connected to the bus, it will reappear after the next Scan.`,
    confirmText: 'Remove',
    danger: true,
  });
  if (!ok || !isMounted || removingAddr.value || savingName.value || busOp.busy.value) return;

  removingAddr.value = addr;
  try {
    await api.removeDevice(addr);
    if (isMounted) {
      cancelSliderTimer(addr);
      delete draftLevels[addr];
      delete lastSentLevels[addr];
      delete expanded[addr];
      delete busyAddr[addr];
      if (editingAddr.value === addr) cancelEdit();
      devices.value = devices.value.filter((x) => x.long_address !== addr);
    }
    if (addr in deviceNames.value) {
      const nextNames = { ...deviceNames.value };
      delete nextNames[addr];
      try {
        await api.saveDaliNames(nextNames);
        if (isMounted) {
          deviceNames.value = nextNames;
          toast.success('Device removed');
        }
      } catch {
        if (isMounted) toast.error('Device removed, but failed to clear custom name');
      }
    } else if (isMounted) {
      toast.success('Device removed');
    }
  } catch (err) {
    if (isMounted) toast.error(getErrorMessage(err, 'Failed to remove device'));
  } finally {
    removingAddr.value = null;
  }
};

const toggleExpand = (addr: string) => {
  expanded[addr] = !expanded[addr];
};

const onDocClick = (e: MouseEvent) => {
  if (menuOpen.value && menuRef.value && !menuRef.value.contains(e.target as Node)) {
    menuOpen.value = false;
  }
};

const onDocKeydown = (e: KeyboardEvent) => {
  if (e.key === 'Escape' && menuOpen.value) {
    menuOpen.value = false;
  }
};

onMounted(() => {
  void loadData();
  unsubBus = busOp.onBusOperationComplete(() => void loadData(true));
  document.addEventListener('click', onDocClick);
  document.addEventListener('keydown', onDocKeydown);
});

onUnmounted(() => {
  isMounted = false;
  if (unsubBus) unsubBus();
  for (const t of sliderTimers.values()) clearTimeout(t);
  sliderTimers.clear();
  document.removeEventListener('click', onDocClick);
  document.removeEventListener('keydown', onDocKeydown);
});
</script>

<template>
  <section class="page">
    <div class="page-head">
      <h1>Devices</h1>
      <div class="row">
        <button
            type="button"
            class="btn btn-sm btn-icon"
            title="Refresh"
            aria-label="Refresh devices"
            :disabled="loading"
            @click="loadData()"
        >
          <AppIcon name="refresh" :size="14" :class="{ spin: loading }" />
        </button>

        <button
            type="button"
            class="btn btn-primary btn-sm"
            :disabled="busOp.busy.value"
            @click="handleScan"
        >
          Scan
        </button>

        <div ref="menuRef" class="dropdown">
          <button
              type="button"
              class="btn btn-sm"
              :disabled="busOp.busy.value"
              aria-haspopup="menu"
              :aria-expanded="menuOpen"
              @click="menuOpen = !menuOpen"
          >
            <span>Commission</span>
            <AppIcon name="chevron-down" :size="13" />
          </button>
          <div v-if="menuOpen" class="dropdown-menu" role="menu">
            <button type="button" class="dropdown-item" role="menuitem" @click="handleCommissionGears">
              Luminaires (Gear)
            </button>
            <button type="button" class="dropdown-item" role="menuitem" @click="handleCommissionInputs">
              Input Devices
            </button>
          </div>
        </div>
      </div>
    </div>

    <div v-if="busOp.busy.value" class="banner banner-accent">
      <div class="row">
        <span class="dot dot-accent dot-pulse" />
        <span>{{ busOp.label.value }}</span>
      </div>
    </div>

    <div v-if="loadError && devices.length > 0" class="banner banner-danger">
      <span>{{ loadError }}</span>
      <button type="button" class="btn btn-sm" :disabled="loading" @click="loadData()">Retry</button>
    </div>

    <div class="toolbar">
      <div class="search-wrap">
        <AppIcon name="search" :size="14" class="search-icon" />
        <input
            v-model="search"
            type="text"
            class="input input-sm search-input"
            placeholder="Filter by name or address…"
        />
        <button
            v-if="search"
            type="button"
            class="search-clear"
            aria-label="Clear filter"
            @click="search = ''"
        >
          <AppIcon name="x" :size="13" />
        </button>
      </div>

      <div class="segmented" role="tablist">
        <button
            type="button"
            role="tab"
            class="segmented-btn"
            :class="{ active: filter === 'all' }"
            :aria-selected="filter === 'all'"
            @click="filter = 'all'"
        >
          All <span class="count">{{ devices.length }}</span>
        </button>
        <button
            type="button"
            role="tab"
            class="segmented-btn"
            :class="{ active: filter === 'gear' }"
            :aria-selected="filter === 'gear'"
            @click="filter = 'gear'"
        >
          Lights <span class="count">{{ gears.length }}</span>
        </button>
        <button
            type="button"
            role="tab"
            class="segmented-btn"
            :class="{ active: filter === 'input' }"
            :aria-selected="filter === 'input'"
            @click="filter = 'input'"
        >
          Inputs <span class="count">{{ inputs.length }}</span>
        </button>
        <button
            v-if="issuesCount > 0 || filter === 'issues'"
            type="button"
            role="tab"
            class="segmented-btn"
            :class="{ active: filter === 'issues' }"
            :aria-selected="filter === 'issues'"
            @click="filter = 'issues'"
        >
          Issues <span class="count count-warn">{{ issuesCount }}</span>
        </button>
      </div>
    </div>

    <div v-if="loading && devices.length === 0" class="panel empty">
      <AppIcon name="refresh" :size="18" class="spin" />
    </div>

    <div v-else-if="loadError && devices.length === 0" class="panel panel-pad">
      <div class="banner banner-danger">
        <span>{{ loadError }}</span>
        <button type="button" class="btn btn-sm" @click="loadData()">Retry</button>
      </div>
    </div>

    <div v-else-if="devices.length === 0" class="panel empty">
      <p>No devices on the bus.</p>
      <button
          type="button"
          class="btn btn-primary btn-sm"
          style="margin-top: 10px;"
          :disabled="busOp.busy.value"
          @click="handleScan"
      >
        Scan bus
      </button>
    </div>

    <div v-else-if="filteredDevices.length === 0" class="panel empty">
      No matching devices.
    </div>

    <template v-else>
      <div v-if="visibleGears.length > 0" class="panel">
        <div class="panel-header">
          <h3>Luminaires</h3>
          <span class="hint mono">{{ visibleGears.length }}</span>
        </div>

        <div
            v-for="d in visibleGears"
            :key="d.long_address"
            class="list-row device-row"
        >
          <div class="device-main">
            <div class="device-ident">
              <span
                  class="dot"
                  :class="
                  !d.available || d.lamp_failure
                    ? 'dot-danger'
                    : getLevel(d) > 0
                      ? 'dot-ok'
                      : ''
                "
              />

              <div class="ident-text">
                <form
                    v-if="editingAddr === d.long_address"
                    class="rename-form"
                    @submit.prevent="saveEdit(d.long_address)"
                >
                  <input
                      :ref="setEditInput"
                      v-model="editingName"
                      type="text"
                      class="input input-sm rename-input"
                      maxlength="48"
                      placeholder="Device name"
                      :disabled="savingName"
                      @keydown.escape.prevent="cancelEdit"
                  />
                  <button type="submit" class="btn btn-primary btn-sm btn-icon" :disabled="savingName" title="Save" aria-label="Save name">
                    <AppIcon name="check" :size="13" />
                  </button>
                  <button type="button" class="btn btn-ghost btn-sm btn-icon" :disabled="savingName" title="Cancel" aria-label="Cancel rename" @click="cancelEdit">
                    <AppIcon name="x" :size="13" />
                  </button>
                </form>

                <div v-else class="name-line">
                  <span class="device-name" @dblclick="startEdit(d)">{{ displayName(d) }}</span>
                  <button
                      type="button"
                      class="edit-btn"
                      title="Rename"
                      :aria-label="`Rename ${displayName(d)}`"
                      @click="startEdit(d)"
                  >
                    <AppIcon name="edit" :size="12" />
                  </button>
                  <span v-if="!d.available" class="badge badge-danger">Offline</span>
                  <span v-else-if="d.lamp_failure" class="badge badge-danger">Fault</span>
                </div>

                <div class="device-sub mono">
                  <span>A{{ d.short_address }}</span>
                  <span class="sep">·</span>
                  <span>{{ d.long_address }}</span>
                  <span class="sep">·</span>
                  <span>{{ deviceTypeTag(d) }}</span>
                </div>
              </div>
            </div>

            <div class="device-controls">
              <button
                  type="button"
                  class="btn btn-ghost btn-sm btn-icon"
                  title="Blink"
                  :aria-label="`Blink ${displayName(d)}`"
                  :disabled="!d.available || busOp.busy.value || Boolean(blinkingAddr)"
                  @click="blinkDevice(d)"
              >
                <AppIcon name="zap" :size="14" :class="{ 'accent-icon': blinkingAddr === d.long_address }" />
              </button>

              <button
                  type="button"
                  class="btn btn-sm power-btn"
                  :class="getLevel(d) > 0 && d.available ? 'btn-primary' : ''"
                  :disabled="!d.available || busOp.busy.value || busyAddr[d.long_address] || blinkingAddr === d.long_address"
                  @click="togglePower(d)"
              >
                <AppIcon name="power" :size="13" />
                <span>{{ getLevel(d) > 0 ? 'ON' : 'OFF' }}</span>
              </button>

              <div class="slider-wrap">
                <input
                    type="range"
                    class="slider"
                    min="0"
                    max="254"
                    step="1"
                    :value="getLevel(d)"
                    :style="{ '--pct': `${(getLevel(d) / 254) * 100}%` }"
                    :disabled="!d.available || busOp.busy.value || busyAddr[d.long_address] || blinkingAddr === d.long_address"
                    :aria-label="`Brightness for ${displayName(d)}`"
                    @input="onSliderInput(d, $event)"
                    @change="onSliderChange(d, $event)"
                />
                <span class="level-val mono">{{ getLevel(d) }}</span>
              </div>

              <button
                  v-if="!d.available"
                  type="button"
                  class="btn btn-danger-soft btn-sm btn-icon"
                  title="Remove device"
                  :aria-label="`Remove ${displayName(d)}`"
                  :disabled="busOp.busy.value || savingName || Boolean(removingAddr)"
                  @click="removeDevice(d)"
              >
                <AppIcon
                    :name="removingAddr === d.long_address ? 'refresh' : 'trash'"
                    :size="14"
                    :class="{ spin: removingAddr === d.long_address }"
                />
              </button>

              <button
                  type="button"
                  class="btn btn-ghost btn-sm btn-icon"
                  :aria-expanded="Boolean(expanded[d.long_address])"
                  title="Parameters"
                  :aria-label="`Parameters for ${displayName(d)}`"
                  @click="toggleExpand(d.long_address)"
              >
                <AppIcon :name="expanded[d.long_address] ? 'chevron-down' : 'chevron-right'" :size="14" />
              </button>
            </div>
          </div>

          <div v-if="expanded[d.long_address]" class="device-details">
            <div class="param-item">
              <span class="param-k">Min / Max</span>
              <span class="mono">{{ d.min ?? '—' }} / {{ d.max ?? '—' }}</span>
            </div>
            <div class="param-item">
              <span class="param-k">Power-on</span>
              <span class="mono">{{ formatDaliLevel(d.on_level) }}</span>
            </div>
            <div class="param-item">
              <span class="param-k">System fail</span>
              <span class="mono">{{ formatDaliLevel(d.fail_level) }}</span>
            </div>
            <div class="param-item">
              <span class="param-k">GTIN</span>
              <span class="mono">{{ d.gtin || '—' }}</span>
            </div>
          </div>
        </div>
      </div>

      <div v-if="visibleInputs.length > 0" class="panel">
        <div class="panel-header">
          <h3>Input Devices</h3>
          <span class="hint mono">{{ visibleInputs.length }}</span>
        </div>

        <div
            v-for="d in visibleInputs"
            :key="d.long_address"
            class="list-row input-row"
        >
          <div class="device-ident">
            <span class="dot" :class="d.available ? 'dot-ok' : 'dot-danger'" />
            <div class="ident-text">
              <form
                  v-if="editingAddr === d.long_address"
                  class="rename-form"
                  @submit.prevent="saveEdit(d.long_address)"
              >
                <input
                    :ref="setEditInput"
                    v-model="editingName"
                    type="text"
                    class="input input-sm rename-input"
                    maxlength="48"
                    placeholder="Sensor name"
                    :disabled="savingName"
                    @keydown.escape.prevent="cancelEdit"
                />
                <button type="submit" class="btn btn-primary btn-sm btn-icon" :disabled="savingName" title="Save" aria-label="Save name">
                  <AppIcon name="check" :size="13" />
                </button>
                <button type="button" class="btn btn-ghost btn-sm btn-icon" :disabled="savingName" title="Cancel" aria-label="Cancel rename" @click="cancelEdit">
                  <AppIcon name="x" :size="13" />
                </button>
              </form>

              <div v-else class="name-line">
                <span class="device-name" @dblclick="startEdit(d)">{{ displayName(d) }}</span>
                <button type="button" class="edit-btn" title="Rename" :aria-label="`Rename ${displayName(d)}`" @click="startEdit(d)">
                  <AppIcon name="edit" :size="12" />
                </button>
              </div>

              <div class="device-sub mono">
                <span>Input A{{ d.short_address }}</span>
                <span class="sep">·</span>
                <span>{{ d.long_address }}</span>
                <template v-if="d.gtin">
                  <span class="sep">·</span>
                  <span>GTIN {{ d.gtin }}</span>
                </template>
              </div>
            </div>
          </div>

          <div class="row input-actions">
            <span class="badge" :class="d.available ? 'badge-ok' : 'badge-danger'">
              {{ d.available ? 'Online' : 'Offline' }}
            </span>
            <button
                v-if="!d.available"
                type="button"
                class="btn btn-danger-soft btn-sm btn-icon"
                title="Remove device"
                :aria-label="`Remove ${displayName(d)}`"
                :disabled="busOp.busy.value || savingName || Boolean(removingAddr)"
                @click="removeDevice(d)"
            >
              <AppIcon
                  :name="removingAddr === d.long_address ? 'refresh' : 'trash'"
                  :size="14"
                  :class="{ spin: removingAddr === d.long_address }"
              />
            </button>
          </div>
        </div>
      </div>
    </template>
  </section>
</template>

<style scoped>
.dropdown {
  position: relative;
}

.dropdown-menu {
  position: absolute;
  top: calc(100% + 4px);
  right: 0;
  z-index: 25;
  min-width: 184px;
  padding: 4px;
  background: var(--bg-elevated);
  border: 1px solid var(--border-strong);
  border-radius: var(--radius);
  box-shadow: var(--shadow-md);
  display: flex;
  flex-direction: column;
}

.dropdown-item {
  width: 100%;
  text-align: left;
  padding: 7px 10px;
  border: 0;
  border-radius: var(--radius-sm);
  background: transparent;
  color: var(--text);
  font: 500 0.8125rem/1.3 var(--font-sans);
  cursor: pointer;
}

.dropdown-item:hover {
  background: var(--bg-subtle);
}

.dropdown-item:focus-visible {
  outline: none;
  box-shadow: inset 0 0 0 2px var(--ring);
}

.toolbar {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 10px;
  flex-wrap: wrap;
}

.search-wrap {
  position: relative;
  flex: 1 1 220px;
  max-width: 320px;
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
  padding-right: 28px;
}

.search-clear {
  position: absolute;
  right: 5px;
  top: 50%;
  transform: translateY(-50%);
  border: 0;
  background: transparent;
  color: var(--text-muted);
  display: inline-flex;
  padding: 3px;
  border-radius: 4px;
  cursor: pointer;
}

.search-clear:hover {
  color: var(--text);
}

.search-clear:focus-visible {
  outline: none;
  box-shadow: 0 0 0 2px var(--ring);
}

.count {
  font-size: 0.6875rem;
  color: var(--text-muted);
  font-family: var(--font-mono);
}

.count-warn {
  color: var(--warn);
}

.device-row {
  display: flex;
  flex-direction: column;
  gap: 10px;
}

.device-main {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
}

.device-ident {
  display: flex;
  align-items: center;
  gap: 10px;
  min-width: 0;
  flex: 1 1 auto;
}

.ident-text {
  min-width: 0;
  flex: 1 1 auto;
  display: flex;
  flex-direction: column;
  gap: 2px;
}

.name-line {
  display: flex;
  align-items: center;
  gap: 6px;
  min-width: 0;
}

.device-name {
  font-weight: 500;
  font-size: 0.9375rem;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.edit-btn {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 22px;
  height: 22px;
  border: 0;
  border-radius: 4px;
  background: transparent;
  color: var(--text-muted);
  cursor: pointer;
  opacity: 0.45;
  flex-shrink: 0;
  transition: opacity var(--ease), background var(--ease), color var(--ease);
}

.device-row:hover .edit-btn,
.input-row:hover .edit-btn,
.edit-btn:focus-visible {
  opacity: 1;
}

.edit-btn:hover {
  background: var(--bg-subtle);
  color: var(--text);
}

.edit-btn:focus-visible {
  outline: none;
  box-shadow: 0 0 0 2px var(--ring);
}

@media (hover: none) {
  .edit-btn {
    opacity: 0.85;
    width: 32px;
    height: 32px;
  }
}

.rename-form {
  display: flex;
  align-items: center;
  gap: 4px;
  max-width: 280px;
}

.rename-input {
  height: 30px;
  font-size: 0.875rem;
}

.device-sub {
  font-size: 0.8125rem;
  color: var(--text-muted);
  display: flex;
  align-items: center;
  gap: 5px;
  flex-wrap: wrap;
}

.sep {
  opacity: 0.5;
}

.device-controls {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-shrink: 0;
}

.power-btn {
  min-width: 68px;
}

.slider-wrap {
  display: flex;
  align-items: center;
  gap: 8px;
  width: 185px;
}

.level-val {
  font-size: 0.8125rem;
  color: var(--text-secondary);
  width: 3ch;
  text-align: right;
  flex-shrink: 0;
}

.accent-icon {
  color: var(--warn);
}

.device-details {
  display: grid;
  grid-template-columns: repeat(4, minmax(0, 1fr));
  gap: 10px 16px;
  padding: 12px 16px;
  background: var(--bg-subtle);
  border-radius: var(--radius);
  font-size: 0.8125rem;
}

.param-item {
  display: flex;
  flex-direction: column;
  gap: 2px;
}

.param-k {
  color: var(--text-muted);
}

.input-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
}

.input-actions {
  flex-shrink: 0;
}

@media (max-width: 680px) {
  .search-wrap {
    max-width: none;
    flex-basis: 100%;
  }

  .device-main {
    flex-direction: column;
    align-items: stretch;
    gap: 10px;
  }

  .device-controls {
    width: 100%;
  }

  .slider-wrap {
    flex: 1 1 auto;
    width: auto;
  }

  .device-details {
    grid-template-columns: repeat(2, minmax(0, 1fr));
  }
}
</style>