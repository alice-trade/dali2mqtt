<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, ref } from 'vue';
import { api, getErrorMessage } from '../api';
import { useBusOperation } from '../composables/useBusOperation';
import { confirmDialog } from '../composables/useConfirm';
import { toast } from '../composables/useToast';
import type { DaliDevice, DeviceNames } from '../types';
import AppIcon from './ui/AppIcon.vue';
import DaliGroupsEditor from './DaliGroupsEditor.vue';
import DaliSceneEditor from './DaliSceneEditor.vue';

const emit = defineEmits<{
  dirty: [value: boolean];
}>();

const busOp = useBusOperation();

const devices = ref<DaliDevice[]>([]);
const deviceNames = ref<DeviceNames>({});
const loading = ref(true);
const loadError = ref('');
const tab = ref<'groups' | 'scenes'>('groups');
const childDirty = ref(false);
let unsubBus: (() => void) | null = null;

const gears = computed(() => devices.value.filter((d) => d.type === 'gear'));

const onChildDirty = (val: boolean) => {
  childDirty.value = val;
  emit('dirty', val);
};

const switchTab = async (next: 'groups' | 'scenes') => {
  if (next === tab.value) return;
  if (childDirty.value) {
    const ok = await confirmDialog({
      title: 'Unsaved changes',
      message: 'Discard unsaved changes before switching?',
      confirmText: 'Discard',
      danger: true,
    });
    if (!ok) return;
    onChildDirty(false);
  }
  tab.value = next;
};

const loadDevices = async (silent = false) => {
  if (!silent) loading.value = true;
  try {
    const [devRes, namesRes] = await Promise.all([api.getDaliDevices(), api.getDaliNames()]);
    devices.value = [...devRes.data].sort((a, b) => a.short_address - b.short_address);
    deviceNames.value = namesRes.data || {};
    loadError.value = '';
  } catch (err) {
    const msg = getErrorMessage(err, 'Failed to load devices');
    loadError.value = msg;
    if (!silent) toast.error(msg);
  } finally {
    loading.value = false;
  }
};

onMounted(() => {
  void loadDevices();
  unsubBus = busOp.onBusOperationComplete(() => void loadDevices(true));
});

onUnmounted(() => {
  if (unsubBus) unsubBus();
  emit('dirty', false);
});
</script>

<template>
  <section class="page">
    <div class="page-head">
      <h1>Groups &amp; Scenes</h1>
      <div class="segmented" role="tablist">
        <button
            type="button"
            role="tab"
            class="segmented-btn"
            :class="{ active: tab === 'groups' }"
            :aria-selected="tab === 'groups'"
            @click="switchTab('groups')"
        >
          Groups
        </button>
        <button
            type="button"
            role="tab"
            class="segmented-btn"
            :class="{ active: tab === 'scenes' }"
            :aria-selected="tab === 'scenes'"
            @click="switchTab('scenes')"
        >
          Scenes
        </button>
      </div>
    </div>

    <div v-if="loadError && devices.length > 0" class="banner banner-danger">
      <span>{{ loadError }}</span>
      <button type="button" class="btn btn-sm" :disabled="loading" @click="loadDevices()">Retry</button>
    </div>

    <div v-if="loading && devices.length === 0" class="panel empty">
      <AppIcon name="refresh" :size="18" class="spin" />
    </div>

    <div v-else-if="loadError && devices.length === 0" class="panel panel-pad">
      <div class="banner banner-danger">
        <span>{{ loadError }}</span>
        <button type="button" class="btn btn-sm" @click="loadDevices()">Retry</button>
      </div>
    </div>

    <div v-else-if="gears.length === 0" class="panel empty">
      No luminaires on the bus. Scan or commission luminaires in Devices first.
    </div>

    <DaliGroupsEditor
        v-else-if="tab === 'groups'"
        :gears="gears"
        :device-names="deviceNames"
        @dirty="onChildDirty"
    />

    <DaliSceneEditor
        v-else
        :gears="gears"
        :device-names="deviceNames"
        @dirty="onChildDirty"
    />
  </section>
</template>