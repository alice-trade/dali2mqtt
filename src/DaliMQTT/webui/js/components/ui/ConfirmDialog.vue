<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { ref, watch } from 'vue';
import { useConfirmState } from '../../composables/useConfirm';

const { state, resolveConfirm } = useConfirmState();
const dialogRef = ref<HTMLDialogElement | null>(null);

watch(
    () => state.value.open,
    (open) => {
      const el = dialogRef.value;
      if (!el) return;
      if (open && !el.open) {
        el.showModal();
      } else if (!open && el.open) {
        el.close();
      }
    },
);

const onBackdropClick = (e: MouseEvent) => {
  if (e.target === dialogRef.value) {
    resolveConfirm(false);
  }
};
</script>

<template>
  <dialog
      ref="dialogRef"
      class="confirm-dialog"
      aria-labelledby="confirm-title"
      aria-describedby="confirm-message"
      @cancel.prevent="resolveConfirm(false)"
      @click="onBackdropClick"
  >
    <div class="confirm-body">
      <h3 id="confirm-title">{{ state.title }}</h3>
      <p id="confirm-message" class="secondary-text">{{ state.message }}</p>
    </div>
    <div class="confirm-actions">
      <button type="button" class="btn" @click="resolveConfirm(false)">
        {{ state.cancelText }}
      </button>
      <button
          type="button"
          class="btn"
          :class="state.danger ? 'btn-danger' : 'btn-primary'"
          @click="resolveConfirm(true)"
      >
        {{ state.confirmText }}
      </button>
    </div>
  </dialog>
</template>

<style scoped>
.confirm-dialog {
  padding: 0;
  border: 1px solid var(--border-strong);
  border-radius: var(--radius-lg);
  background: var(--bg-elevated);
  color: var(--text);
  box-shadow: var(--shadow-md);
  width: min(380px, calc(100vw - 32px));
  margin: auto;
}

.confirm-dialog::backdrop {
  background: var(--backdrop);
  backdrop-filter: blur(2px);
}

.confirm-body {
  padding: 18px 18px 14px;
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.confirm-body p {
  font-size: 0.8125rem;
  line-height: 1.5;
}

.confirm-actions {
  display: flex;
  justify-content: flex-end;
  gap: 8px;
  padding: 12px 18px;
  border-top: 1px solid var(--border);
}
</style>