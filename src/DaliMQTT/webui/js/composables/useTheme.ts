/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import { computed, ref } from 'vue';

export type ThemePreference = 'system' | 'light' | 'dark';

const STORAGE_KEY = 'dali_theme';
const preference = ref<ThemePreference>('system');
const systemDark = ref(false);
let initialized = false;

function applyTheme(): void {
  const resolved = preference.value === 'system'
      ? (systemDark.value ? 'dark' : 'light')
      : preference.value;
  document.documentElement.dataset.theme = resolved;
}

export function initTheme(): void {
  if (initialized) return;
  initialized = true;

  const saved = localStorage.getItem(STORAGE_KEY);
  if (saved === 'light' || saved === 'dark' || saved === 'system') {
    preference.value = saved;
  }

  const mq = window.matchMedia?.('(prefers-color-scheme: dark)');
  if (mq) {
    systemDark.value = mq.matches;
    mq.addEventListener('change', (e) => {
      systemDark.value = e.matches;
      if (preference.value === 'system') applyTheme();
    });
  }
  applyTheme();
}

export function useTheme() {
  const isDark = computed(() =>
      preference.value === 'system' ? systemDark.value : preference.value === 'dark',
  );

  const toggleTheme = (): void => {
    preference.value = isDark.value ? 'light' : 'dark';
    localStorage.setItem(STORAGE_KEY, preference.value);
    applyTheme();
  };

  return { isDark, toggleTheme };
}