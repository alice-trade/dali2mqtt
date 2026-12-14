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

watch(
    () => props.otaInfo,
    (val) => {
      if (val) {
        ota.value = val;
        if (val.is_updating && !uploading.value) {
          startRemoteOtaPolling();
        }
      }
    },
);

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
    if (selectedFile.value !== file) return;
    const digest = await window.crypto.subtle.digest('SHA-256', buf);
    if (selectedFile.value !== file) return;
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

const onFileChange = (e: Event) => {
  const input = e.target as HTMLInputElement;
  pickFile(input.files?.[0] ?? null);
  input.value = '';
};

const onDrop = (e: DragEvent) => {
  dragOver.value = false;
  if (uploading.value) return;
  const file = e.dataTransfer?.files?.[0] ?? null;
  if (file) pickFile(file);
};

const waitForReconnect = () => {
  clearTimers();
  const gen = pollGen;
  const poll = () => {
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
        reloadTimer = setTimeout(() => window.location.reload(), 800);
      } catch (err) {
        if (gen !== pollGen) return;
        if (axios.isAxiosError(err) && err.response?.status === 401) {
          clearTimers();
          window.location.reload();
          return;
        }
        poll();
      }
    }, 2500);
  };
  poll();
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

  const ok = await confirmDialog({
    title: 'Flash firmware',
    message: `Flash "${file.name}" (${(file.size / 1024).toFixed(1)} KB)? The bridge will reboot automatically.`,
    confirmText: 'Flash',
  });
  if (!ok) return;

  uploading.value = true;
  statusError.value = false;
  progress.value = 0;
  statusText.value = 'Uploading firmware…';

  try {
    await api.uploadFirmware(
        file,
        (pct) => {
          progress.value = pct;
          statusText.value = pct < 100 ? `Uploading (${pct}%)…` : 'Verifying image…';
        },
        sha256.value.trim() || undefined,
    );
    progress.value = 100;
    statusText.value = 'Flashed. Rebooting…';
    waitForReconnect();
  } catch (err) {
    uploading.value = false;
    statusError.value = true;
    statusText.value = getErrorMessage(err, 'Firmware upload failed');
  }
};

const handleReboot = async () => {
  const ok = await confirmDialog({
    title: 'Reboot bridge',
    message: 'Restart the device now? Active connections will drop briefly.',
    confirmText: 'Reboot',
    danger: true,
  });
  if (!ok) return;

  rebooting.value = true;
  try {
    await api.reboot();
    toast.info('Rebooting bridge…');
    waitForReconnect();
  } catch (err) {
    rebooting.value = false;
    toast.error(getErrorMessage(err, 'Reboot failed'));
  }
};

onMounted(() => {
  if (ota.value?.is_updating) {
    startRemoteOtaPolling();
  }
});

onUnmounted(clearTimers);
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
          <input
              ref="fileInput"
              type="file"
              accept=".bin,application/octet-stream"
              class="sr-only"
              @change="onFileChange"
          />

          <div
              class="dropzone"
              :class="{ over: dragOver }"
              @click="fileInput?.click()"
              @dragover.prevent="dragOver = true"
              @dragleave="dragOver = false"
              @drop.prevent="onDrop"
          >
            <AppIcon name="upload" :size="18" class="muted" />
            <span v-if="!selectedFile" class="secondary-text">Drop <code>.bin</code> firmware here or click to select</span>
            <div v-else class="row">
              <strong class="mono">{{ selectedFile.name }}</strong>
              <span class="hint mono">{{ (selectedFile.size / 1024).toFixed(1) }} KB</span>
            </div>
          </div>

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
      <div>
        <h3>Reboot</h3>
        <span class="hint">Restart bridge firmware</span>
      </div>
      <button type="button" class="btn btn-danger-soft btn-sm" :disabled="uploading || rebooting" @click="handleReboot">
        <AppIcon name="power" :size="13" />
        <span>{{ rebooting ? 'Rebooting…' : 'Reboot' }}</span>
      </button>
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

.dropzone:hover,
.dropzone.over {
  border-color: var(--accent);
  background: var(--accent-soft);
}

.reboot-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
}
</style>