/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import { computed, readonly, ref } from 'vue';
import axios from 'axios';
import { api, getErrorMessage } from '../api';
import type { BusOperationState } from '../types';
import { toast } from './useToast';

const status = ref<BusOperationState>('idle');
let pollTimer: ReturnType<typeof setInterval> | null = null;
let completionMessage: string | null = null;
const listeners = new Set<() => void>();

const LABELS: Record<BusOperationState, string> = {
  idle: 'Idle',
  scanning: 'Scanning bus…',
  initializing: 'Commissioning…',
  refreshing_groups: 'Syncing groups…',
};

function stopPolling(): void {
  if (pollTimer) {
    clearInterval(pollTimer);
    pollTimer = null;
  }
}

function notifyCompleted(): void {
  for (const fn of listeners) {
    fn();
  }
}

function ensurePolling(): void {
  if (pollTimer) return;
  pollTimer = setInterval(async () => {
    try {
      const res = await api.getDaliStatus();
      const next = res.data.status;
      status.value = next;
      if (next === 'idle') {
        stopPolling();
        const msg = completionMessage;
        completionMessage = null;
        if (msg) toast.success(msg);
        notifyCompleted();
      }
    } catch {
      stopPolling();
      status.value = 'idle';
      completionMessage = null;
    }
  }, 1500);
}

export async function syncBusOperation(): Promise<BusOperationState> {
  try {
    const res = await api.getDaliStatus();
    status.value = res.data.status;
    if (status.value !== 'idle') {
      ensurePolling();
    }
  } catch {
    // Ignore transient errors on initial sync
  }
  return status.value;
}

export function resetBusOperation(): void {
  stopPolling();
  status.value = 'idle';
  completionMessage = null;
}

export function onBusOperationComplete(cb: () => void): () => void {
  listeners.add(cb);
  return () => listeners.delete(cb);
}

export async function runBusOperation(
    kind: Exclude<BusOperationState, 'idle'>,
    request: () => Promise<unknown>,
    doneMessage: string,
): Promise<boolean> {
  try {
    await request();
    status.value = kind;
    completionMessage = doneMessage;
    ensurePolling();
    return true;
  } catch (err) {
    if (axios.isAxiosError(err) && err.response?.status === 409) {
      toast.info('Bus operation already in progress');
      await syncBusOperation();
      return false;
    }
    toast.error(getErrorMessage(err, 'Failed to start bus operation'));
    return false;
  }
}

export function useBusOperation() {
  return {
    status: readonly(status),
    busy: computed(() => status.value !== 'idle'),
    label: computed(() => LABELS[status.value]),
    syncBusOperation,
    runBusOperation,
    onBusOperationComplete,
  };
}