<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, ref, watch } from 'vue';
import axios from 'axios';
import { api, getErrorMessage } from '../api';
import { confirmDialog } from '../composables/useConfirm';
import { toast } from '../composables/useToast';
import type { OtaInfo } from '../types';
import AppIcon from './ui/AppIcon.vue';

const props = defineProps<{
  otaInfo?: OtaInfo;
  hasUnsavedSettings?: boolean;
}>();

const emit = defineEmits<{
  busy: [value: boolean];
  'before-reload': [];
}>();

const ota = ref<OtaInfo | undefined>(props.otaInfo);
const selectedFile = ref<File | null>(null);
const sha256 = ref('');
const shaAutoComputed = ref(false);
const dragOver = ref(false);
const fileInput = ref<HTMLInputElement | null>(null);

const uploading = ref(false);
const rebooting = ref(false);
const progress = ref(0);
const statusText = ref('');
const statusError = ref(false);

let otaPollTimer: ReturnType<typeof setTimeout> | null = null;
let reconnectTimer: ReturnType<typeof setTimeout> | null = null;
let reloadTimer: ReturnType<typeof setTimeout> | null = null;
let pollGen = 0;
let isMounted = true;

const isBusy = computed(() => uploading.value || rebooting.value);

watch(isBusy, (val) => emit('busy', val), { immediate: true });

const syncOtaInfo = (val?: OtaInfo) => {
  if (!val) return;
  ota.value = val;
  if (val.is_updating && !uploading.value) {
    startRemoteOtaPolling();
  } else if (!uploading.value && !rebooting.value && val.status === 'failed' && val.last_error && !statusText.value) {
    statusError.value = true;
    statusText.value = val.last_error;
  }
};

watch(() => props.otaInfo, syncOtaInfo);

const shaValid = computed(() => {
  const s = sha256.value.trim();
  return s === '' || /^[0-9a-fA-F]{64}$/.test(s);
});

const clearTimers = () => {
  pollGen++;
  if (otaPollTimer) {
    clearTimeout(otaPollTimer);
    otaPollTimer = null;
  }
  if (reconnectTimer) {
    clearTimeout(reconnectTimer);
    reconnectTimer = null;
  }
  if (reloadTimer) {
    clearTimeout(reloadTimer);
    reloadTimer = null;
  }
};

const computeSha256 = async (file: File) => {
  sha256.value = '';
  shaAutoComputed.value = false;
  if (!window.crypto?.subtle) return;
  try {
    const buf = await file.arrayBuffer();
    if (!isMounted || selectedFile.value !== file) return;
    const digest = await window.crypto.subtle.digest('SHA-256', buf);
    if (!isMounted || selectedFile.value !== file) return;
    const bytes = new Uint8Array(digest);
    sha256.value = Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
    shaAutoComputed.value = true;
  } catch {
    //
  }
};

const pickFile = (file: File | null) => {
  selectedFile.value = file;
  statusText.value = '';
  statusError.value = false;
  if (!file && fileInput.value) {
    fileInput.value.value = '';
  }
  if (file) {
    void computeSha256(file);
  } else {
    sha256.value = '';
    shaAutoComputed.value = false;
  }
};

const acceptBinFile = (file: File | null) => {
  if (!file) {
    pickFile(null);
    return;
  }
  if (!file.name.toLowerCase().endsWith('.bin')) {
    pickFile(null);
    statusError.value = true;
    statusText.value = 'Select a .bin firmware file';
    return;
  }
  pickFile(file);
};

const onFileChange = (e: Event) => {
  const input = e.target as HTMLInputElement;
  acceptBinFile(input.files?.[0] ?? null);
  input.value = '';
};

const onDrop = (e: DragEvent) => {
  dragOver.value = false;
  if (uploading.value || rebooting.value) return;
  const file = e.dataTransfer?.files?.[0] ?? null;
  if (file) acceptBinFile(file);
};

const triggerReload = () => {
  if (!isMounted) return;
  emit('before-reload');
  window.location.reload();
};

const waitForReconnect = () => {
  clearTimers();
  const gen = pollGen;
  const poll = (delayMs: number) => {
    reconnectTimer = setTimeout(async () => {
      reconnectTimer = null;
      if (gen !== pollGen) return;
      try {
        await api.getInfo(4000);
        if (gen !== pollGen) return;
        clearTimers();
        if (uploading.value) {
          statusText.value = 'Device is back online. Reloading…';
        }
        reloadTimer = setTimeout(triggerReload, 800);
      } catch (err) {
        if (gen !== pollGen) return;
        if (axios.isAxiosError(err) && err.response?.status === 401) {
          clearTimers();
          triggerReload();
          return;
        }
        poll(2500);
      }
    }, delayMs);
  };
  poll(3000);
};

const startRemoteOtaPolling = () => {
  clearTimers();
  const gen = pollGen;
  uploading.value = true;
  statusError.value = false;
  let strikes = 0;

  const poll = () => {
    otaPollTimer = setTimeout(async () => {
      otaPollTimer = null;
      if (gen !== pollGen) return;
      try {
        const res = await api.getInfo(5000);
        if (gen !== pollGen) return;
        strikes = 0;
        ota.value = res.data.ota;
        const st = ota.value?.status;
        if (st === 'success') {
          statusText.value = 'Update complete. Rebooting…';
          progress.value = 100;
          waitForReconnect();
          return;
        } else if (st === 'failed') {
          clearTimers();
          uploading.value = false;
          statusError.value = true;
          statusText.value = ota.value?.last_error || 'OTA update failed';
          return;
        } else if (ota.value?.is_updating || st === 'in_progress') {
          progress.value = ota.value?.percentage ?? 0;
          statusText.value = `Flashing firmware (${progress.value}%)…`;
        } else {
          clearTimers();
          uploading.value = false;
          return;
        }
      } catch {
        if (gen !== pollGen) return;
        strikes++;
        statusText.value = `Waiting for device (${strikes})…`;
        if (strikes >= 3) {
          waitForReconnect();
          return;
        }
      }
      if (gen === pollGen) poll();
    }, 2000);
  };
  poll();
};

const handleUpload = async () => {
  const file = selectedFile.value;
  if (!file || !shaValid.value) return;

  const extra = props.hasUnsavedSettings ? ' Unsaved settings will be lost.' : '';
  const ok = await confirmDialog({
    title: 'Flash firmware',
    message: `Flash "${file.name}" (${(file.size / 1024).toFixed(1)} KB)? The bridge will reboot automatically.${extra}`,
    confirmText: 'Flash',
  });
  if (!ok || !isMounted) return;

  uploading.value = true;
  statusError.value = false;
  progress.value = 0;
  statusText.value = 'Uploading firmware…';

  try {
    await api.uploadFirmware(
        file,
        (pct) => {
          if (!isMounted) return;
          progress.value = pct;
          statusText.value = pct < 100 ? `Uploading (${pct}%)…` : 'Verifying image…';
        },
        sha256.value.trim() || undefined,
    );
    if (!isMounted) return;
    progress.value = 100;
    statusText.value = 'Flashed. Rebooting…';
    waitForReconnect();
  } catch (err) {
    if (!isMounted) return;
    uploading.value = false;
    statusError.value = true;
    statusText.value = getErrorMessage(err, 'Firmware upload failed');
  }
};

const handleReboot = async () => {
  const extra = props.hasUnsavedSettings ? ' Unsaved settings will be lost.' : '';
  const ok = await confirmDialog({
    title: 'Reboot bridge',
    message: `Restart the device now? Active connections will drop briefly.${extra}`,
    confirmText: 'Reboot',
    danger: true,
  });
  if (!ok || !isMounted) return;

  rebooting.value = true;
  try {
    await api.reboot();
    if (!isMounted) return;
    waitForReconnect();
  } catch (err) {
    if (!isMounted) return;
    rebooting.value = false;
    toast.error(getErrorMessage(err, 'Reboot failed'));
  }
};

onMounted(() => {
  syncOtaInfo(ota.value);
});

onUnmounted(() => {
  isMounted = false;
  clearTimers();
  emit('busy', false);
});
</script>

<template>
  <div class="maint-stack">
    <div class="panel">
      <div class="panel-header">
        <h3>Firmware Update</h3>
        <div v-if="ota" class="row">
          <span v-if="ota.installed_version" class="badge mono">v{{ ota.installed_version }}</span>
          <span v-if="ota.running_partition" class="badge mono">{{ ota.running_partition }}</span>
          <span v-if="ota.pending_verify" class="badge badge-warn">Pending verify</span>
        </div>
      </div>

      <div class="panel-pad ota-body">
        <template v-if="uploading">
          <div class="row">
            <span class="secondary-text">{{ statusText }}</span>
            <span class="spacer" />
            <span class="mono hint">{{ progress }}%</span>
          </div>
          <div class="progress">
            <div class="progress-bar" :style="{ width: `${progress}%` }" />
          </div>
          <span class="hint">Do not disconnect power during update.</span>
        </template>

        <template v-else>
          <label
              class="dropzone"
              :class="{ over: dragOver, disabled: rebooting }"
              @dragover.prevent="dragOver = true"
              @dragleave="dragOver = false"
              @drop.prevent="onDrop"
          >
            <input
                ref="fileInput"
                type="file"
                accept=".bin,application/octet-stream"
                class="sr-only"
                :disabled="rebooting"
                @change="onFileChange"
            />
            <AppIcon name="upload" :size="18" class="muted" />
            <span v-if="!selectedFile" class="secondary-text">Drop <code>.bin</code> firmware here or click to select</span>
            <span v-else class="row">
              <strong class="mono">{{ selectedFile.name }}</strong>
              <span class="hint mono">{{ (selectedFile.size / 1024).toFixed(1) }} KB</span>
            </span>
          </label>

          <div v-if="selectedFile" class="field">
            <div class="row">
              <label class="label" for="ota-sha">SHA-256</label>
              <span v-if="shaAutoComputed" class="hint">Auto-computed</span>
              <span v-else class="hint">Optional</span>
            </div>
            <input
                id="ota-sha"
                v-model="sha256"
                type="text"
                class="input input-sm mono"
                :class="{ invalid: !shaValid }"
                placeholder="64 hex characters"
                autocomplete="off"
                @input="shaAutoComputed = false"
            />
            <span v-if="!shaValid" class="error-text">Must be 64 hex characters</span>
          </div>

          <div class="row">
            <button
                type="button"
                class="btn btn-primary btn-sm"
                :disabled="!selectedFile || !shaValid || rebooting"
                @click="handleUpload"
            >
              Upload &amp; Flash
            </button>
            <button
                v-if="selectedFile"
                type="button"
                class="btn btn-ghost btn-sm"
                @click="pickFile(null)"
            >
              Clear
            </button>
            <span v-if="statusText" :class="statusError ? 'error-text' : 'hint'">{{ statusText }}</span>
          </div>
        </template>
      </div>
    </div>

    <div class="panel panel-pad reboot-row">
      <template v-if="rebooting">
        <div class="row">
          <AppIcon name="refresh" :size="15" class="spin" />
          <span class="secondary-text">Rebooting bridge. Waiting for reconnect…</span>
        </div>
      </template>
      <template v-else>
        <div>
          <h3>Reboot</h3>
          <span class="hint">Restart bridge firmware</span>
        </div>
        <button type="button" class="btn btn-danger-soft btn-sm" :disabled="uploading" @click="handleReboot">
          <AppIcon name="power" :size="13" />
          <span>Reboot</span>
        </button>
      </template>
    </div>
  </div>
</template>

<style scoped>
.maint-stack {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.ota-body {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.dropzone {
  display: flex;
  flex-direction: column;
  align-items: center;
  justify-content: center;
  gap: 6px;
  padding: 20px 16px;
  border: 1px dashed var(--border-strong);
  border-radius: var(--radius);
  background: var(--bg-subtle);
  cursor: pointer;
  text-align: center;
  font-size: 0.8125rem;
  transition: border-color var(--ease), background var(--ease);
}

.dropzone > * {
  pointer-events: none;
}

.dropzone:hover,
.dropzone.over {
  border-color: var(--accent);
  background: var(--accent-soft);
}

.dropzone:focus-within {
  border-color: var(--accent);
  box-shadow: 0 0 0 3px var(--ring);
}

.dropzone.disabled {
  opacity: 0.55;
  cursor: not-allowed;
  pointer-events: none;
}

.reboot-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
}
</style>