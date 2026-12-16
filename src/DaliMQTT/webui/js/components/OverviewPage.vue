<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, ref } from 'vue';
import { api, getErrorMessage } from '../api';
import { useBusOperation } from '../composables/useBusOperation';
import { toast } from '../composables/useToast';
import type { SystemInfo } from '../types';
import AppIcon from './ui/AppIcon.vue';

const emit = defineEmits<{
  'info-updated': [info: SystemInfo];
  'open-devices': [filter: 'all' | 'gear' | 'input' | 'issues'];
}>();

const busOp = useBusOperation();

const info = ref<SystemInfo | null>(null);
const loading = ref(true);
const loadError = ref('');
const liveUptime = ref(0);
const detailsOpen = ref(false);

let tickTimer: ReturnType<typeof setInterval> | null = null;
let refreshTimer: ReturnType<typeof setInterval> | null = null;
let unsubBus: (() => void) | null = null;

const LOG_LEVELS: Record<number, string> = {
  0: 'None',
  1: 'Error',
  2: 'Warn',
  3: 'Info',
  4: 'Debug',
  5: 'Verbose',
};

const formatUptime = (totalSec: number): string => {
  if (!Number.isFinite(totalSec) || totalSec < 0) return '—';
  let s = Math.floor(totalSec);
  const d = Math.floor(s / 86400);
  s %= 86400;
  const h = Math.floor(s / 3600);
  s %= 3600;
  const m = Math.floor(s / 60);
  const sec = s % 60;
  const pad = (n: number) => String(n).padStart(2, '0');
  return d > 0 ? `${d}d ${pad(h)}:${pad(m)}:${pad(sec)}` : `${pad(h)}:${pad(m)}:${pad(sec)}`;
};

const netConnected = computed(() => info.value?.net_status === 'Connected');
const mqttConnected = computed(() => info.value?.mqtt_status === 'Connected');
const busFault = computed(() => info.value?.bus_health === 'short_circuit');

const totalDevices = computed(() => (info.value?.gears_count ?? 0) + (info.value?.inputs_count ?? 0));
const issuesCount = computed(() => (info.value?.fault_count ?? 0) + (info.value?.offline_count ?? 0));

const busStatusText = computed(() => {
  if (busFault.value) return 'Bus Fault';
  if (busOp.busy.value) return busOp.label.value;
  return 'Healthy';
});

const busDotClass = computed(() => {
  if (busFault.value) return 'dot-danger';
  if (busOp.busy.value) return 'dot-accent dot-pulse';
  return 'dot-ok';
});

const busSummary = computed(() => {
  if (!info.value) return '—';
  if (totalDevices.value === 0) return 'No devices';
  const parts: string[] = [];
  parts.push(`${info.value.gears_count} ${info.value.gears_count === 1 ? 'light' : 'lights'}`);
  if (info.value.inputs_count > 0) {
    parts.push(`${info.value.inputs_count} ${info.value.inputs_count === 1 ? 'input' : 'inputs'}`);
  }
  return parts.join(' · ');
});

const issuesSummary = computed(() => {
  if (!info.value) return '';
  const parts: string[] = [];
  if (info.value.fault_count > 0) {
    parts.push(`${info.value.fault_count} lamp ${info.value.fault_count === 1 ? 'fault' : 'faults'}`);
  }
  if (info.value.offline_count > 0) parts.push(`${info.value.offline_count} offline`);
  return parts.join(' · ');
});

const freeHeapKb = computed(() => {
  if (!info.value) return '—';
  return `${(info.value.free_heap / 1024).toFixed(1)} KB`;
});

const loadInfo = async (silent = false) => {
  if (!silent) loading.value = true;
  try {
    const res = await api.getInfo();
    info.value = res.data;
    liveUptime.value = Math.floor(res.data.uptime_seconds || 0);
    loadError.value = '';
    emit('info-updated', res.data);
  } catch (err) {
    const msg = getErrorMessage(err, 'Failed to load status');
    loadError.value = msg;
    if (!silent) toast.error(msg);
  } finally {
    loading.value = false;
  }
};

const handleQuickScan = async () => {
  await busOp.runBusOperation('scanning', () => api.daliScan(), 'Bus scan complete');
};

onMounted(() => {
  void loadInfo();
  unsubBus = busOp.onBusOperationComplete(() => void loadInfo(true));
  tickTimer = setInterval(() => {
    if (info.value && !loadError.value) liveUptime.value += 1;
  }, 1000);
  refreshTimer = setInterval(() => {
    if (!document.hidden) void loadInfo(true);
  }, 15000);
});

onUnmounted(() => {
  if (tickTimer) clearInterval(tickTimer);
  if (refreshTimer) clearInterval(refreshTimer);
  if (unsubBus) unsubBus();
});
</script>

<template>
  <section class="page">
    <div class="page-head">
      <h1>Overview</h1>
      <button
          type="button"
          class="btn btn-sm"
          :disabled="loading"
          @click="loadInfo()"
      >
        <AppIcon name="refresh" :size="14" :class="{ spin: loading }" />
        <span>Refresh</span>
      </button>
    </div>

    <div v-if="loadError && !info" class="panel panel-pad">
      <div class="banner banner-danger">
        <span>{{ loadError }}</span>
        <button type="button" class="btn btn-sm" @click="loadInfo()">Retry</button>
      </div>
    </div>

    <template v-else-if="info">
      <div v-if="loadError" class="banner banner-danger">
        <div class="row">
          <AppIcon name="alert" :size="15" />
          <span>{{ loadError }}</span>
        </div>
        <button type="button" class="btn btn-sm" :disabled="loading" @click="loadInfo()">
          Retry
        </button>
      </div>

      <div v-if="busFault" class="banner banner-danger">
        <div class="row">
          <AppIcon name="alert" :size="15" />
          <span>DALI bus fault — short circuit or no bus power</span>
        </div>
      </div>

      <div v-else-if="issuesCount > 0" class="banner banner-warn">
        <div class="row">
          <AppIcon name="alert" :size="15" />
          <span>{{ issuesSummary }}</span>
        </div>
        <button type="button" class="btn btn-sm" @click="emit('open-devices', 'issues')">
          Inspect
        </button>
      </div>

      <div v-else-if="totalDevices === 0 && !busOp.busy.value" class="banner">
        <span class="secondary-text">No DALI devices found yet.</span>
        <button type="button" class="btn btn-primary btn-sm" @click="handleQuickScan">
          Scan bus
        </button>
      </div>

      <div class="kpi-grid">
        <div class="panel kpi-card">
          <span class="kpi-label">Network</span>
          <div class="kpi-value">
            <span class="dot" :class="netConnected ? 'dot-ok' : 'dot-danger'" />
            <span>{{ info.net_status }}</span>
          </div>
          <span class="kpi-sub mono">{{ info.ip }} · {{ info.network_type }}</span>
        </div>

        <div class="panel kpi-card">
          <span class="kpi-label">MQTT</span>
          <div class="kpi-value">
            <span class="dot" :class="mqttConnected ? 'dot-ok' : 'dot-danger'" />
            <span>{{ info.mqtt_status }}</span>
          </div>
          <span class="kpi-sub">
            {{ netConnected ? (mqttConnected ? 'Broker active' : 'Reconnecting') : 'Waiting for network' }}
          </span>
        </div>

        <button
            type="button"
            class="panel kpi-card kpi-clickable"
            @click="emit('open-devices', issuesCount > 0 ? 'issues' : 'all')"
        >
          <span class="kpi-label kpi-label-row">
            <span>DALI Bus</span>
            <AppIcon name="chevron-right" :size="14" class="kpi-arrow" />
          </span>
          <div class="kpi-value">
            <span class="dot" :class="busDotClass" />
            <span>{{ busStatusText }}</span>
          </div>
          <span class="kpi-sub">{{ busSummary }}</span>
        </button>

        <div class="panel kpi-card">
          <span class="kpi-label">System</span>
          <div class="kpi-value mono">v{{ info.version }}</div>
        </div>
      </div>

      <details
          class="disclosure"
          :open="detailsOpen"
          @toggle="detailsOpen = ($event.target as HTMLDetailsElement).open"
      >
        <summary>
          <span>System details</span>
          <AppIcon :name="detailsOpen ? 'chevron-down' : 'chevron-right'" :size="15" />
        </summary>
        <dl class="meta-grid">
          <div class="meta-item">
            <dt>Chip</dt>
            <dd class="mono">{{ info.chip_model }} ({{ info.chip_cores }} {{ info.chip_cores === 1 ? 'core' : 'cores' }})</dd>
          </div>
          <div class="meta-item">
            <dt>Free Heap</dt>
            <dd class="mono">{{ freeHeapKb }}</dd>
          </div>
          <div class="meta-item">
            <dt>Uptime</dt>
            <dd class="mono">{{ formatUptime(liveUptime) }}</dd>
          </div>
          <div class="meta-item">
            <dt>Log Level</dt>
            <dd>{{ LOG_LEVELS[info.firmware_verbosity_level] ?? info.firmware_verbosity_level }}</dd>
          </div>
          <div v-if="info.ota" class="meta-item">
            <dt>Partition</dt>
            <dd class="row">
              <span class="mono">{{ info.ota.running_partition || '—' }}</span>
              <span v-if="info.ota.pending_verify" class="badge badge-warn">Pending verify</span>
            </dd>
          </div>
          <div class="meta-item">
            <dt>DALI Task</dt>
            <dd>{{ info.dali_status }}</dd>
          </div>
        </dl>
        <dl v-if="info.bus_stats" class="meta-grid meta-grid-sep">
          <div class="meta-item">
            <dt>DALI TX Frames</dt>
            <dd class="mono">{{ info.bus_stats.tx_frames }}</dd>
          </div>
          <div class="meta-item">
            <dt>DALI RX Frames</dt>
            <dd class="mono">{{ info.bus_stats.rx_frames }}</dd>
          </div>
          <div class="meta-item">
            <dt>Collisions</dt>
            <dd class="mono" :class="{ 'val-warn': info.bus_stats.collisions > 50 }">
              {{ info.bus_stats.collisions }}
            </dd>
          </div>
          <div class="meta-item">
            <dt>TX Retries</dt>
            <dd class="mono" :class="{ 'val-warn': info.bus_stats.tx_retries > 25 }">
              {{ info.bus_stats.tx_retries }}
            </dd>
          </div>
          <div class="meta-item">
            <dt>Noise Errors</dt>
            <dd class="mono" :class="{ 'val-warn': info.bus_stats.noise_corrupted > 25 }">
              {{ info.bus_stats.noise_corrupted }}
            </dd>
          </div>
          <div class="meta-item">
            <dt>TX Timeouts</dt>
            <dd class="mono" :class="{ 'val-danger': info.bus_stats.timeouts > 5 }">
              {{ info.bus_stats.timeouts }}
            </dd>
          </div>
        </dl>
      </details>
    </template>

    <div v-else class="panel empty">
      <AppIcon name="refresh" :size="18" class="spin" />
    </div>
  </section>
</template>

<style scoped>
.kpi-grid {
  display: grid;
  grid-template-columns: repeat(4, minmax(0, 1fr));
  gap: 12px;
}

@media (max-width: 820px) {
  .kpi-grid {
    grid-template-columns: repeat(2, minmax(0, 1fr));
  }
}

@media (max-width: 420px) {
  .kpi-grid {
    grid-template-columns: 1fr;
  }
}

.kpi-card {
  padding: 18px 20px;
  display: flex;
  flex-direction: column;
  gap: 8px;
  text-align: left;
  color: inherit;
  font: inherit;
}

.kpi-clickable {
  cursor: pointer;
  transition: border-color var(--ease), background var(--ease);
}

.kpi-clickable:hover {
  border-color: var(--border-strong);
  background: var(--bg-subtle);
}

.kpi-clickable:focus-visible {
  outline: none;
  box-shadow: 0 0 0 3px var(--ring);
}

.kpi-label {
  font-size: 0.8125rem;
  font-weight: 500;
  color: var(--text-muted);
}

.kpi-label-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
}

.kpi-arrow {
  color: var(--text-muted);
  transition: transform var(--ease), color var(--ease);
}

.kpi-clickable:hover .kpi-arrow {
  color: var(--text);
  transform: translateX(2px);
}

.kpi-value {
  display: flex;
  align-items: center;
  gap: 8px;
  font-size: 1.125rem;
  font-weight: 600;
  line-height: 1.3;
}

.kpi-sub {
  font-size: 0.8125rem;
  color: var(--text-secondary);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.meta-grid {
  margin: 0;
  padding: 16px 20px;
  display: grid;
  grid-template-columns: repeat(3, minmax(0, 1fr));
  gap: 14px 20px;
}

@media (max-width: 680px) {
  .meta-grid {
    grid-template-columns: repeat(2, minmax(0, 1fr));
  }
}

.meta-item {
  display: flex;
  flex-direction: column;
  gap: 2px;
}

.meta-item dt {
  font-size: 0.8125rem;
  color: var(--text-muted);
}

.meta-item dd {
  margin: 0;
  font-size: 0.875rem;
  color: var(--text);
}

.meta-grid-sep {
  border-top: 1px solid var(--border);
}

.meta-item dd.val-warn {
  color: var(--warn);
}

.meta-item dd.val-danger {
  color: var(--danger-text);
}
</style>