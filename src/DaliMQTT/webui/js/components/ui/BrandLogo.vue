<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
const props = withDefaults(defineProps<{
  size?: number;
}>(), {
  size: 30,
});
</script>

<template>
  <svg
      :width="props.size"
      :height="props.size"
      viewBox="0 0 32 32"
      fill="none"
      aria-hidden="true"
      class="brand-logo"
  >
    <rect width="32" height="32" rx="8" fill="var(--accent)" />
    <path d="M15 6.05A10 10 0 0 0 15 25.95Z" fill="var(--accent-fg)" />
    <rect x="17.4" y="8.2" width="6" height="3.6" rx="1.8" fill="var(--accent-fg)" opacity="0.8" />
    <rect x="17.4" y="14.2" width="8.6" height="3.6" rx="1.8" fill="var(--accent-fg)" opacity="0.8" />
    <rect x="17.4" y="20.2" width="6" height="3.6" rx="1.8" fill="var(--accent-fg)" opacity="0.8" />
  </svg>
</template>

<style scoped>
.brand-logo {
  display: block;
  flex-shrink: 0;
}
</style>