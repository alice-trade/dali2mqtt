<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
-->

<script setup lang="ts">
import { onMounted, ref, watch } from 'vue'
import { useData } from 'vitepress'

const props = defineProps<{ code: string }>()
const { isDark } = useData()
const svg = ref('')
let seq = 0

async function render() {
  const { default: mermaid } = await import('mermaid')
  mermaid.initialize({
    startOnLoad: false,
    theme: isDark.value ? 'dark' : 'default',
  })
  const id = `mmd-${Math.random().toString(36).slice(2)}-${++seq}`
  const res = await mermaid.render(id, decodeURIComponent(props.code))
  svg.value = res.svg
}

onMounted(render)
watch(isDark, render)
</script>

<template>
  <div class="mermaid-wrap" v-html="svg" />
</template>

<style scoped>
.mermaid-wrap {
  display: flex;
  justify-content: center;
  overflow-x: auto;
  margin: 16px 0;
}
</style>