/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import { readonly, ref } from 'vue';

export type ToastTone = 'success' | 'error' | 'info';

export interface ToastItem {
  id: number;
  tone: ToastTone;
  message: string;
}

const items = ref<ToastItem[]>([]);
const timers = new Map<number, ReturnType<typeof setTimeout>>();
let nextId = 1;

function dismiss(id: number): void {
  const timer = timers.get(id);
  if (timer) {
    clearTimeout(timer);
    timers.delete(id);
  }
  items.value = items.value.filter((t) => t.id !== id);
}

function push(tone: ToastTone, message: string, durationMs?: number): void {
  const id = nextId++;
  items.value = [...items.value.slice(-3), { id, tone, message }];
  const timeout = durationMs ?? (tone === 'error' ? 5000 : 3200);
  const timer = setTimeout(() => dismiss(id), timeout);
  timers.set(id, timer);
}

export function useToast() {
  return {
    toasts: readonly(items),
    dismiss,
    toast: {
      success: (msg: string) => push('success', msg),
      error: (msg: string) => push('error', msg),
      info: (msg: string) => push('info', msg),
    },
  };
}

export const toast = {
  success: (msg: string) => push('success', msg),
  error: (msg: string) => push('error', msg),
  info: (msg: string) => push('info', msg),
};