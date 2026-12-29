<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
-->

<script setup lang="ts">
import { computed, onMounted, ref, watch } from 'vue'
import { withBase } from 'vitepress'

type NetVariant = 'wifi' | 'eth'

interface EspManifest {
  name: string
  version: string
  builds?: { chipFamily: string }[]
}

const OPTIONS: { id: NetVariant; title: string; sub: string }[] = [
  { id: 'wifi', title: 'Wi-Fi', sub: 'STA & Provisioning AP' },
  { id: 'eth', title: 'Ethernet', sub: 'W5500 SPI (DHCP)' },
]

const variant = ref<NetVariant>('wifi')
const webSerialSupported = ref(true)
const ready = ref(false)
const loading = ref(true)
const manifest = ref<EspManifest | null>(null)
const manifestError = ref(false)
let loadSeq = 0

const manifestUrl = computed(() =>
    withBase(`/firmware/manifest-${variant.value}.json`),
)

const chips = computed(() =>
    manifest.value?.builds?.map((b) => b.chipFamily) ?? [],
)

async function loadManifest() {
  const seq = ++loadSeq
  loading.value = true
  manifestError.value = false
  try {
    const res = await fetch(manifestUrl.value, { cache: 'no-cache' })
    if (!res.ok) throw new Error(`HTTP ${res.status}`)
    const data = (await res.json()) as EspManifest
    if (seq !== loadSeq) return
    manifest.value = data
  } catch {
    if (seq !== loadSeq) return
    manifest.value = null
    manifestError.value = true
  } finally {
    if (seq === loadSeq) loading.value = false
  }
}

onMounted(async () => {
  webSerialSupported.value = 'serial' in navigator
  if (webSerialSupported.value) {
    await import('esp-web-tools')
    ready.value = true
  }
  await loadManifest()
})

watch(variant, loadManifest)
</script>

<template>
  <div class="flasher">
    <div class="flasher-head">
      <span class="flasher-title">DALI2MQTT Firmware</span>
      <span v-if="manifest?.version" class="pill mono">v{{ manifest.version }}</span>
    </div>

    <div class="flasher-body">
      <div class="variant-grid" role="radiogroup" aria-label="Network interface">
        <button
            v-for="opt in OPTIONS"
            :key="opt.id"
            type="button"
            role="radio"
            class="variant-btn"
            :class="{ active: variant === opt.id }"
            :aria-checked="variant === opt.id"
            @click="variant = opt.id"
        >
          <svg
              v-if="opt.id === 'wifi'"
              class="variant-ico"
              width="16"
              height="16"
              viewBox="0 0 24 24"
              fill="none"
              stroke="currentColor"
              stroke-width="1.75"
              stroke-linecap="round"
              stroke-linejoin="round"
              aria-hidden="true"
          >
            <path d="M5 12.55a11 11 0 0 1 14.08 0" />
            <path d="M8.53 16.11a6 6 0 0 1 6.95 0" />
            <path d="M12 20h.01" />
          </svg>
          <svg
              v-else
              class="variant-ico"
              width="16"
              height="16"
              viewBox="0 0 24 24"
              fill="none"
              stroke="currentColor"
              stroke-width="1.75"
              stroke-linecap="round"
              stroke-linejoin="round"
              aria-hidden="true"
          >
            <rect x="3" y="4" width="18" height="16" rx="2" />
            <path d="M7 9v4" />
            <path d="M12 9v4" />
            <path d="M17 9v4" />
          </svg>
          <span class="variant-text">
            <strong>{{ opt.title }}</strong>
            <span>{{ opt.sub }}</span>
          </span>
        </button>
      </div>

      <div v-if="chips.length" class="chip-row">
        <span class="chip-label">Targets</span>
        <div class="chip-list">
          <span v-for="chip in chips" :key="chip" class="pill mono">{{ chip }}</span>
        </div>
      </div>

      <p v-if="!webSerialSupported" class="notice">
        Requires Web Serial API — open over HTTPS in <strong>Chrome</strong>, <strong>Edge</strong>, or <strong>Opera</strong>.
      </p>
      <p v-else-if="manifestError" class="notice">
        Firmware manifest unavailable. Download binaries from
        <a href="https://github.com/alice-trade/dali2mqtt/releases" target="_blank" rel="noopener noreferrer">
          GitHub Releases
        </a>.
      </p>
    </div>

    <div class="flasher-foot">
      <esp-web-install-button v-if="webSerialSupported && ready && manifest" :manifest="manifestUrl">
        <button slot="activate" type="button" class="install-btn">
          <svg
              width="15"
              height="15"
              viewBox="0 0 24 24"
              fill="none"
              stroke="currentColor"
              stroke-width="2"
              stroke-linecap="round"
              stroke-linejoin="round"
              aria-hidden="true"
          >
            <path d="M13 2 3 14h9l-1 8 10-12h-9l1-8z" />
          </svg>
          <span>Connect &amp; Flash</span>
        </button>
      </esp-web-install-button>
      <button v-else type="button" class="install-btn" disabled>
        {{ loading ? 'Loading…' : 'Unavailable' }}
      </button>
    </div>
  </div>
</template>

<style scoped>
.flasher {
  margin: 20px 0;
  border: 1px solid var(--vp-c-divider);
  border-radius: 12px;
  background: var(--vp-c-bg-soft);
  overflow: hidden;
}

.flasher-head {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
  padding: 12px 18px;
  border-bottom: 1px solid var(--vp-c-divider);
}

.flasher-title {
  font-size: 0.9375rem;
  font-weight: 600;
  color: var(--vp-c-text-1);
}

.flasher-body {
  display: flex;
  flex-direction: column;
  gap: 14px;
  padding: 16px 18px;
}

.variant-grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 10px;
}

.variant-btn {
  display: flex;
  align-items: center;
  gap: 10px;
  padding: 10px 12px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 8px;
  background: var(--vp-c-bg);
  color: var(--vp-c-text-2);
  text-align: left;
  cursor: pointer;
  transition: border-color 0.15s ease, background 0.15s ease, color 0.15s ease;
}

.variant-btn:hover {
  border-color: var(--vp-c-text-3);
  color: var(--vp-c-text-1);
}

.variant-btn.active {
  border-color: var(--vp-c-brand-1);
  background: var(--vp-c-brand-soft);
  color: var(--vp-c-text-1);
}

.variant-btn:focus-visible {
  outline: 2px solid var(--vp-c-brand-1);
  outline-offset: 1px;
}

.variant-ico {
  flex-shrink: 0;
  color: var(--vp-c-text-3);
}

.variant-btn.active .variant-ico {
  color: var(--vp-c-brand-1);
}

.variant-text {
  display: flex;
  flex-direction: column;
  line-height: 1.3;
  min-width: 0;
}

.variant-text strong {
  font-size: 0.875rem;
  font-weight: 600;
}

.variant-text span {
  font-size: 0.75rem;
  color: var(--vp-c-text-2);
}

.chip-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 10px;
  flex-wrap: wrap;
}

.chip-label {
  font-size: 0.8125rem;
  color: var(--vp-c-text-2);
}

.chip-list {
  display: flex;
  align-items: center;
  gap: 6px;
  flex-wrap: wrap;
}

.pill {
  display: inline-flex;
  align-items: center;
  height: 24px;
  padding: 0 8px;
  border-radius: 6px;
  border: 1px solid var(--vp-c-divider);
  background: var(--vp-c-bg);
  color: var(--vp-c-text-2);
  font-size: 0.75rem;
  font-weight: 500;
}

.mono {
  font-family: var(--vp-font-family-mono);
  font-variant-numeric: tabular-nums;
}

.notice {
  margin: 0;
  padding: 10px 12px;
  border-radius: 8px;
  background: var(--vp-c-warning-soft);
  color: var(--vp-c-warning-text);
  font-size: 0.8125rem;
  line-height: 1.45;
}

.flasher-foot {
  display: flex;
  align-items: center;
  justify-content: flex-end;
  gap: 12px;
  padding: 12px 18px;
  border-top: 1px solid var(--vp-c-divider);
  background: var(--vp-c-bg);
}

.install-btn {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  gap: 7px;
  height: 38px;
  padding: 0 18px;
  border: 1px solid var(--vp-button-brand-border);
  border-radius: 8px;
  background: var(--vp-button-brand-bg);
  color: var(--vp-button-brand-text);
  font-size: 0.875rem;
  font-weight: 600;
  cursor: pointer;
  transition: background 0.15s ease, border-color 0.15s ease, opacity 0.15s ease;
}

.install-btn:hover:not(:disabled) {
  border-color: var(--vp-button-brand-hover-border);
  background: var(--vp-button-brand-hover-bg);
  color: var(--vp-button-brand-hover-text);
}

.install-btn:disabled {
  opacity: 0.5;
  cursor: not-allowed;
}

@media (max-width: 540px) {
  .variant-grid {
    grid-template-columns: 1fr;
  }

  .flasher-foot {
    flex-direction: column;
    align-items: stretch;
  }

  .install-btn {
    width: 100%;
  }
}
</style>