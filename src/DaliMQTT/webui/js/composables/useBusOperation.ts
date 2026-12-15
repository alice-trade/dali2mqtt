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
let pollTimer: ReturnType<typeof setTimeout> | null = null;
let polling = false;
let pollSession = 0;
let errorStrikes = 0;
let completionMessage: string | null = null;
const listeners = new Set<() => void>();

const LABELS: Record<BusOperationState, string> = {
  idle: 'Idle',
  scanning: 'Scanning bus…',
  initializing: 'Commissioning…',
  refreshing_groups: 'Syncing groups…',
};

function stopPolling(): void {
  polling = false;
  pollSession++;
  errorStrikes = 0;
  if (pollTimer) {
    clearTimeout(pollTimer);
    pollTimer = null;
  }
}

function notifyCompleted(): void {
  for (const fn of listeners) {
    fn();
  }
}

function schedulePoll(session: number): void {
  pollTimer = setTimeout(async () => {
    pollTimer = null;
    if (!polling || session !== pollSession) return;
    try {
      const res = await api.getDaliStatus(5000);
      if (!polling || session !== pollSession) return;
      errorStrikes = 0;
      const next = res.data.status;
      status.value = next;
      if (next === 'idle') {
        stopPolling();
        const msg = completionMessage;
        completionMessage = null;
        if (msg) toast.success(msg);
        notifyCompleted();
        return;
      }
    } catch (err) {
      if (!polling || session !== pollSession) return;
      if (axios.isAxiosError(err) && err.response?.status === 401) {
        resetBusOperation();
        return;
      }
      errorStrikes++;
      if (errorStrikes >= 3) {
        stopPolling();
        status.value = 'idle';
        completionMessage = null;
        toast.error(getErrorMessage(err, 'Lost connection to bridge'));
        return;
      }
    }
    if (polling && session === pollSession) {
      schedulePoll(session);
    }
  }, 1500);
}

function ensurePolling(): void {
  if (polling) return;
  polling = true;
  errorStrikes = 0;
  schedulePoll(pollSession);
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
    stopPolling();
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