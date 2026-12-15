<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { useToast } from '../../composables/useToast';
import AppIcon from './AppIcon.vue';

const { toasts, dismiss } = useToast();
</script>

<template>
  <div class="toast-host">
    <TransitionGroup name="toast">
      <div
          v-for="item in toasts"
          :key="item.id"
          class="toast"
          :class="`toast-${item.tone}`"
          :role="item.tone === 'error' ? 'alert' : 'status'"
          :aria-live="item.tone === 'error' ? 'assertive' : 'polite'"
      >
        <span class="dot" :class="item.tone === 'success' ? 'dot-ok' : item.tone === 'error' ? 'dot-danger' : 'dot-accent'" />
        <span class="toast-msg">{{ item.message }}</span>
        <button type="button" class="toast-close" aria-label="Dismiss" @click="dismiss(item.id)">
          <AppIcon name="x" :size="14" />
        </button>
      </div>
    </TransitionGroup>
  </div>
</template>

<style scoped>
.toast-host {
  position: fixed;
  top: calc(var(--header-h) + 12px);
  right: 16px;
  z-index: 60;
  display: flex;
  flex-direction: column;
  gap: 8px;
  max-width: calc(100vw - 32px);
  width: 320px;
  pointer-events: none;
}

@media (max-width: 680px) {
  .toast-host {
    right: 12px;
    left: 12px;
    width: auto;
  }
}

.toast {
  pointer-events: auto;
  display: flex;
  align-items: center;
  gap: 10px;
  padding: 10px 12px;
  background: var(--bg-elevated);
  border: 1px solid var(--border-strong);
  border-radius: var(--radius);
  box-shadow: var(--shadow-md);
  font-size: 0.8125rem;
}

.toast-msg {
  flex: 1 1 auto;
  min-width: 0;
  overflow-wrap: anywhere;
}

.toast-close {
  display: inline-flex;
  padding: 2px;
  border: 0;
  background: transparent;
  color: var(--text-muted);
  cursor: pointer;
  border-radius: 4px;
}

.toast-close:hover {
  color: var(--text);
}

.toast-close:focus-visible {
  outline: none;
  box-shadow: 0 0 0 2px var(--ring);
}

.toast-enter-active,
.toast-leave-active {
  transition: opacity 160ms ease, transform 160ms ease;
}

.toast-enter-from,
.toast-leave-to {
  opacity: 0;
  transform: translateY(-8px);
}
</style>