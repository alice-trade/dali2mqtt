/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import { readonly, ref } from 'vue';

export interface ConfirmOptions {
  title: string;
  message: string;
  confirmText?: string;
  cancelText?: string;
  danger?: boolean;
}

interface ConfirmState extends Required<ConfirmOptions> {
  open: boolean;
}

const state = ref<ConfirmState>({
  open: false,
  title: '',
  message: '',
  confirmText: 'Confirm',
  cancelText: 'Cancel',
  danger: false,
});

let pendingResolve: ((value: boolean) => void) | null = null;

export function confirmDialog(options: ConfirmOptions): Promise<boolean> {
  if (pendingResolve) {
    pendingResolve(false);
    pendingResolve = null;
  }
  state.value = {
    open: true,
    title: options.title,
    message: options.message,
    confirmText: options.confirmText ?? 'Confirm',
    cancelText: options.cancelText ?? 'Cancel',
    danger: options.danger ?? false,
  };
  return new Promise<boolean>((resolve) => {
    pendingResolve = resolve;
  });
}

export function resolveConfirm(result: boolean): void {
  state.value.open = false;
  const fn = pendingResolve;
  pendingResolve = null;
  if (fn) fn(result);
}

export function useConfirmState() {
  return { state: readonly(state), resolveConfirm };
}