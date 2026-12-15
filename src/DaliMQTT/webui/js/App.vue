<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, ref } from 'vue';
import axios from 'axios';
import { api, clearAuth, getErrorMessage, onUnauthorized, setAuthToken } from './api';
import { resetBusOperation, useBusOperation } from './composables/useBusOperation';
import { confirmDialog } from './composables/useConfirm';
import { useTheme } from './composables/useTheme';
import type { AppRoute, SystemInfo } from './types';
import AppIcon, { type IconName } from './components/ui/AppIcon.vue';
import BrandLogo from './components/ui/BrandLogo.vue';
import ConfirmDialog from './components/ui/ConfirmDialog.vue';
import ToastHost from './components/ui/ToastHost.vue';
import LoginView from './components/LoginView.vue';
import SetupWizard from './components/SetupWizard.vue';
import OverviewPage from './components/OverviewPage.vue';
import DevicesPage from './components/DevicesPage.vue';
import GroupsScenesPage from './components/GroupsScenesPage.vue';
import SettingsPage from './components/SettingsPage.vue';

const NAV_ITEMS: { id: AppRoute; label: string; shortLabel: string; icon: IconName }[] = [
  { id: 'overview', label: 'Overview', shortLabel: 'Overview', icon: 'activity' },
  { id: 'devices', label: 'Devices', shortLabel: 'Devices', icon: 'bulb' },
  { id: 'groups', label: 'Groups & Scenes', shortLabel: 'Groups', icon: 'layers' },
  { id: 'settings', label: 'Settings', shortLabel: 'Settings', icon: 'settings' },
];

const VALID_ROUTES = new Set<string>(NAV_ITEMS.map((i) => i.id));

const { isDark, toggleTheme } = useTheme();
const busOp = useBusOperation();

const authChecking = ref(true);
const bootError = ref('');
const loggedIn = ref(false);
const configured = ref(true);
const systemInfo = ref<SystemInfo | null>(null);
const loginNotice = ref('');
const activeRoute = ref<AppRoute>('overview');
const hasUnsavedChanges = ref(false);
const otaBusy = ref(false);
const devicesFilter = ref<'all' | 'gear' | 'input' | 'issues'>('all');

let navigating = false;
let statusTimer: ReturnType<typeof setInterval> | null = null;

const mqttConnected = computed(() => systemInfo.value?.mqtt_status === 'Connected');

function parseHashRoute(): AppRoute {
  const raw = window.location.hash.replace(/^#\/?/, '').split('?')[0];
  return VALID_ROUTES.has(raw) ? (raw as AppRoute) : 'overview';
}

function setHash(route: AppRoute, mode: 'push' | 'replace' = 'push'): void {
  const target = `#${route}`;
  if (window.location.hash !== target) {
    if (mode === 'push') {
      window.history.pushState(null, '', target);
    } else {
      window.history.replaceState(null, '', target);
    }
  }
}

async function navigate(route: AppRoute, pushHistory = true): Promise<void> {
  if (route === activeRoute.value || navigating) return;

  if (otaBusy.value || hasUnsavedChanges.value) {
    navigating = true;
    let ok = false;
    try {
      ok = await confirmDialog(
          otaBusy.value
              ? {
                  title: 'Update in progress',
                  message: 'Leave this page while firmware update or reboot is active?',
                  confirmText: 'Leave',
                  danger: true,
                }
              : {
                  title: 'Unsaved changes',
                  message: 'Leave this page and discard unsaved changes?',
                  confirmText: 'Discard',
                  danger: true,
                },
      );
    } finally {
      navigating = false;
    }
    if (!ok) {
      setHash(activeRoute.value, 'replace');
      return;
    }
    hasUnsavedChanges.value = false;
    otaBusy.value = false;
  }

  if (route !== 'devices') {
    devicesFilter.value = 'all';
  }
  activeRoute.value = route;
  setHash(route, pushHistory ? 'push' : 'replace');
}

const openDevices = (filter: 'all' | 'gear' | 'input' | 'issues') => {
  devicesFilter.value = filter;
  void navigate('devices');
};

const onPopState = () => {
  if (!loggedIn.value || !configured.value) return;
  const next = parseHashRoute();
  if (next !== activeRoute.value) {
    void navigate(next, false);
  }
};

const onBeforeUnload = (e: BeforeUnloadEvent) => {
  if (!hasUnsavedChanges.value && !otaBusy.value) return;
  e.preventDefault();
  e.returnValue = '';
};

function stopStatusTimer(): void {
  if (statusTimer) {
    clearInterval(statusTimer);
    statusTimer = null;
  }
}

function startStatusTimer(): void {
  stopStatusTimer();
  statusTimer = setInterval(async () => {
    if (document.hidden || !loggedIn.value || !configured.value || activeRoute.value === 'overview') return;
    try {
      const res = await api.getInfo();
      systemInfo.value = res.data;
    } catch {
      // Net. errors
    }
  }, 30000);
}

const enterSession = (info: SystemInfo) => {
  systemInfo.value = info;
  configured.value = info.configured;
  bootError.value = '';
  loginNotice.value = '';
  loggedIn.value = true;

  if (info.configured) {
    activeRoute.value = parseHashRoute();
    setHash(activeRoute.value, 'replace');
    void busOp.syncBusOperation();
    startStatusTimer();
  }
};

const handleLogout = (notice = '') => {
  stopStatusTimer();
  resetBusOperation();
  clearAuth();
  localStorage.removeItem('auth');
  loggedIn.value = false;
  hasUnsavedChanges.value = false;
  otaBusy.value = false;
  bootError.value = '';
  systemInfo.value = null;
  loginNotice.value = notice;
};

const requestLogout = async () => {
  if (otaBusy.value || hasUnsavedChanges.value) {
    const ok = await confirmDialog(
        otaBusy.value
            ? {
                title: 'Update in progress',
                message: 'Sign out while firmware update or reboot is active?',
                confirmText: 'Sign out',
                danger: true,
              }
            : {
                title: 'Unsaved changes',
                message: 'Sign out and discard unsaved changes?',
                confirmText: 'Sign out',
                danger: true,
              },
    );
    if (!ok) return;
  }
  handleLogout();
};

const handleSetupCompleted = async () => {
  try {
    const res = await api.getInfo();
    enterSession(res.data);
  } catch {
    window.location.reload();
  }
};

const checkStoredSession = async () => {
  const token = localStorage.getItem('auth');
  if (!token) {
    authChecking.value = false;
    return;
  }
  authChecking.value = true;
  bootError.value = '';
  try {
    setAuthToken(token);
    const res = await api.getInfo();
    enterSession(res.data);
  } catch (err) {
    if (axios.isAxiosError(err) && err.response?.status === 401) {
      handleLogout();
    } else {
      bootError.value = getErrorMessage(err, 'Device unreachable');
    }
  } finally {
    authChecking.value = false;
  }
};

onMounted(() => {
  onUnauthorized(() => {
    if (loggedIn.value) {
      handleLogout('Session expired');
    }
  });
  window.addEventListener('popstate', onPopState);
  window.addEventListener('beforeunload', onBeforeUnload);
  void checkStoredSession();
});

onUnmounted(() => {
  onUnauthorized(null);
  window.removeEventListener('popstate', onPopState);
  window.removeEventListener('beforeunload', onBeforeUnload);
  stopStatusTimer();
  resetBusOperation();
});
</script>

<template>
  <div v-if="authChecking" class="boot-screen" role="status" aria-label="Loading">
    <AppIcon name="refresh" :size="20" class="spin muted" />
  </div>

  <div v-else-if="bootError" class="boot-screen">
    <div class="panel panel-pad boot-card">
      <div class="banner banner-danger">
        <span>{{ bootError }}</span>
      </div>
      <div class="row">
        <button type="button" class="btn btn-primary btn-sm" @click="checkStoredSession">
          Retry
        </button>
        <button type="button" class="btn btn-ghost btn-sm" @click="handleLogout()">
          Sign out
        </button>
      </div>
    </div>
  </div>

  <LoginView
      v-else-if="!loggedIn"
      :notice="loginNotice"
      @authenticated="enterSession"
  />

  <SetupWizard
      v-else-if="!configured"
      :network-type="systemInfo?.network_type || 'Wi-Fi'"
      @logout="(notice) => handleLogout(notice)"
      @completed="handleSetupCompleted"
  />

  <div v-else class="app-shell">
    <header class="topbar">
      <div class="container topbar-inner">
        <a href="#overview" class="brand" @click.prevent="navigate('overview')">
          <BrandLogo :size="30" />
          <span class="brand-name" :class="{ 'hide-xs': busOp.busy.value }">DALI Bridge</span>
        </a>

        <nav class="top-nav" aria-label="Primary">
          <a
              v-for="item in NAV_ITEMS"
              :key="item.id"
              :href="`#${item.id}`"
              class="nav-link"
              :class="{ active: activeRoute === item.id }"
              :aria-current="activeRoute === item.id ? 'page' : undefined"
              @click.prevent="navigate(item.id)"
          >
            {{ item.label }}
          </a>
        </nav>

        <div class="topbar-right">
          <span v-if="busOp.busy.value" class="badge badge-accent bus-badge">
            <span class="dot dot-accent dot-pulse" />
            <span>{{ busOp.label.value }}</span>
          </span>

          <span
              v-if="systemInfo"
              class="mqtt-pill"
              :title="`MQTT: ${systemInfo.mqtt_status}`"
          >
            <span class="dot" :class="mqttConnected ? 'dot-ok' : 'dot-danger'" />
            <span class="mqtt-label">MQTT</span>
          </span>

          <button
              type="button"
              class="btn btn-ghost btn-icon btn-sm"
              :title="isDark ? 'Light theme' : 'Dark theme'"
              :aria-label="isDark ? 'Switch to light theme' : 'Switch to dark theme'"
              @click="toggleTheme"
          >
            <AppIcon :name="isDark ? 'sun' : 'moon'" :size="15" />
          </button>

          <button
              type="button"
              class="btn btn-ghost btn-icon btn-sm"
              title="Sign out"
              aria-label="Sign out"
              @click="requestLogout"
          >
            <AppIcon name="logout" :size="15" />
          </button>
        </div>
      </div>
    </header>

    <main class="container app-main">
      <OverviewPage
        v-if="activeRoute === 'overview'"
        @info-updated="(info) => (systemInfo = info)"
        @open-devices="openDevices"
      />
      <DevicesPage
        v-else-if="activeRoute === 'devices'"
        :initial-filter="devicesFilter"
      />
      <GroupsScenesPage
        v-else-if="activeRoute === 'groups'"
        @dirty="(v) => (hasUnsavedChanges = v)"
      />
      <SettingsPage
        v-else-if="activeRoute === 'settings'"
        @dirty="(v) => (hasUnsavedChanges = v)"
        @ota-busy="(v) => (otaBusy = v)"
        @logout="(notice) => handleLogout(notice)"
        @info-updated="(info) => (systemInfo = info)"
      />
    </main>

    <nav class="bottom-nav" aria-label="Mobile">
      <button
          v-for="item in NAV_ITEMS"
          :key="item.id"
          type="button"
          class="bottom-nav-btn"
          :class="{ active: activeRoute === item.id }"
          :aria-current="activeRoute === item.id ? 'page' : undefined"
          @click="navigate(item.id)"
      >
        <AppIcon :name="item.icon" :size="18" />
        <span>{{ item.shortLabel }}</span>
      </button>
    </nav>
  </div>

  <ToastHost />
  <ConfirmDialog />
</template>

<style scoped>
.boot-screen {
  min-height: 100dvh;
  display: grid;
  place-items: center;
}

.boot-card {
  width: min(360px, calc(100vw - 32px));
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.app-shell {
  min-height: 100dvh;
  display: flex;
  flex-direction: column;
}

.topbar {
  position: sticky;
  top: 0;
  z-index: 30;
  height: var(--header-h);
  background: var(--bg);
  background: color-mix(in srgb, var(--bg) 86%, transparent);
  backdrop-filter: blur(10px);
  border-bottom: 1px solid var(--border);
}

.topbar-inner {
  height: 100%;
  display: flex;
  align-items: center;
  gap: 20px;
}

.brand {
  display: inline-flex;
  align-items: center;
  gap: 8px;
  color: var(--text);
  font-weight: 600;
  font-size: 1rem;
  letter-spacing: -0.015em;
  text-decoration: none;
  flex-shrink: 0;
}

.brand:hover {
  text-decoration: none;
}

.brand:focus-visible {
  outline: none;
  border-radius: var(--radius-sm);
  box-shadow: 0 0 0 3px var(--ring);
}

.top-nav {
  display: flex;
  align-items: center;
  gap: 4px;
}

.nav-link {
  padding: 7px 12px;
  border-radius: var(--radius-sm);
  color: var(--text-secondary);
  font-size: 0.875rem;
  font-weight: 500;
  white-space: nowrap;
  text-decoration: none;
  transition: background var(--ease), color var(--ease);
}

.nav-link:hover {
  color: var(--text);
  background: var(--bg-subtle);
  text-decoration: none;
}

.nav-link:focus-visible {
  outline: none;
  box-shadow: 0 0 0 3px var(--ring);
}

.nav-link.active {
  color: var(--text);
  background: var(--bg-subtle);
}

.topbar-right {
  margin-left: auto;
  display: flex;
  align-items: center;
  gap: 6px;
  min-width: 0;
}

.bus-badge {
  max-width: 150px;
}

.bus-badge > span:last-child {
  min-width: 0;
  overflow: hidden;
  text-overflow: ellipsis;
}

.mqtt-pill {
  display: inline-flex;
  align-items: center;
  gap: 6px;
  height: 28px;
  padding: 0 10px;
  border-radius: var(--radius-full);
  border: 1px solid var(--border);
  background: var(--bg-elevated);
  font-size: 0.8125rem;
  font-weight: 500;
  color: var(--text-secondary);
}

.app-main {
  flex: 1;
  padding-top: 24px;
  padding-bottom: 40px;
}

.bottom-nav {
  display: none;
}

@media (max-width: 680px) {
  .topbar-inner {
    gap: 10px;
  }

  .top-nav {
    display: none;
  }

  .topbar-right {
    gap: 4px;
  }

  .mqtt-pill {
    padding: 0 8px;
    font-size: 0.75rem;
  }

  .app-main {
    padding-top: 14px;
    padding-bottom: calc(var(--bottom-nav-h) + env(safe-area-inset-bottom) + 20px);
  }

  .bottom-nav {
    position: fixed;
    left: 0;
    right: 0;
    bottom: 0;
    z-index: 30;
    display: grid;
    grid-template-columns: repeat(4, 1fr);
    height: calc(var(--bottom-nav-h) + env(safe-area-inset-bottom));
    padding-bottom: env(safe-area-inset-bottom);
    background: var(--bg-elevated);
    background: color-mix(in srgb, var(--bg-elevated) 92%, transparent);
    backdrop-filter: blur(10px);
    border-top: 1px solid var(--border);
  }

  .bottom-nav-btn {
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    gap: 3px;
    border: 0;
    background: transparent;
    color: var(--text-muted);
    font: 500 0.75rem/1 var(--font-sans);
    cursor: pointer;
  }

  .bottom-nav-btn.active {
    color: var(--accent-text);
  }

  .bottom-nav-btn:focus-visible {
    outline: none;
    box-shadow: inset 0 0 0 2px var(--ring);
  }
}

@media (max-width: 440px) {
  .brand-name.hide-xs {
    display: none;
  }
}
</style>