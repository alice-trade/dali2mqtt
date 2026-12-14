<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { onMounted, ref } from 'vue';
import axios from 'axios';
import { api, clearAuth, getErrorMessage, setAuth } from '../api';
import { useTheme } from '../composables/useTheme';
import type { SystemInfo } from '../types';
import AppIcon from './ui/AppIcon.vue';

const props = defineProps<{
  notice?: string;
}>();

const emit = defineEmits<{
  authenticated: [info: SystemInfo];
}>();

const { isDark, toggleTheme } = useTheme();

const username = ref('admin');
const password = ref('');
const showPassword = ref(false);
const loading = ref(false);
const error = ref('');
const passwordInput = ref<HTMLInputElement | null>(null);

const handleSubmit = async () => {
  error.value = '';
  const user = username.value.trim();
  if (!user || !password.value) {
    error.value = 'Enter username and password';
    return;
  }

  loading.value = true;
  try {
    const token = setAuth(user, password.value);
    const res = await api.getInfo();
    localStorage.setItem('auth', token);
    emit('authenticated', res.data);
  } catch (err) {
    clearAuth();
    localStorage.removeItem('auth');
    if (axios.isAxiosError(err) && err.response?.status === 401) {
      error.value = 'Invalid username or password';
    } else {
      error.value = getErrorMessage(err, 'Failed to connect');
    }
  } finally {
    loading.value = false;
  }
};

onMounted(() => {
  if (username.value) {
    passwordInput.value?.focus();
  }
});
</script>

<template>
  <div class="auth-screen">
    <button
        type="button"
        class="btn btn-ghost btn-icon theme-corner"
        :title="isDark ? 'Light theme' : 'Dark theme'"
        @click="toggleTheme"
    >
      <AppIcon :name="isDark ? 'sun' : 'moon'" :size="16" />
    </button>

    <div class="panel auth-card">
      <div class="auth-brand">
        <span class="brand-mark">
          <AppIcon name="bulb" :size="18" />
        </span>
        <div>
          <h1>DALI2MQTT</h1>
          <p class="hint">Sign in to continue</p>
        </div>
      </div>

      <div v-if="props.notice && !error" class="banner banner-warn">
        {{ props.notice }}
      </div>

      <form class="auth-form" @submit.prevent="handleSubmit">
        <div class="field">
          <label class="label" for="login-user">Username</label>
          <input
              id="login-user"
              v-model="username"
              type="text"
              class="input"
              autocomplete="username"
              :disabled="loading"
              required
          />
        </div>

        <div class="field">
          <label class="label" for="login-pass">Password</label>
          <div class="pass-wrap">
            <input
                id="login-pass"
                ref="passwordInput"
                v-model="password"
                :type="showPassword ? 'text' : 'password'"
                class="input pass-input"
                autocomplete="current-password"
                :disabled="loading"
                required
            />
            <button
                type="button"
                class="pass-toggle"
                :aria-label="showPassword ? 'Hide password' : 'Show password'"
                @click="showPassword = !showPassword"
            >
              <AppIcon :name="showPassword ? 'eye-off' : 'eye'" :size="15" />
            </button>
          </div>
        </div>

        <p v-if="error" class="error-text" role="alert">{{ error }}</p>

        <button type="submit" class="btn btn-primary submit-btn" :disabled="loading">
          <AppIcon v-if="loading" name="refresh" :size="14" class="spin" />
          <span>{{ loading ? 'Signing in…' : 'Sign in' }}</span>
        </button>
      </form>
    </div>
  </div>
</template>

<style scoped>
.auth-screen {
  min-height: 100dvh;
  display: grid;
  place-items: center;
  padding: 20px 16px;
  position: relative;
}

.theme-corner {
  position: fixed;
  top: 12px;
  right: 12px;
}

.auth-card {
  width: min(390px, 100%);
  padding: 26px;
  display: flex;
  flex-direction: column;
  gap: 16px;
}

.auth-brand {
  display: flex;
  align-items: center;
  gap: 12px;
}

.brand-mark {
  width: 36px;
  height: 36px;
  border-radius: var(--radius);
  background: var(--accent-soft);
  color: var(--accent);
  display: inline-flex;
  align-items: center;
  justify-content: center;
  flex-shrink: 0;
}

.auth-form {
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.pass-wrap {
  position: relative;
}

.pass-input {
  padding-right: 36px;
}

.pass-toggle {
  position: absolute;
  top: 50%;
  right: 6px;
  transform: translateY(-50%);
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 26px;
  height: 26px;
  border: 0;
  border-radius: var(--radius-sm);
  background: transparent;
  color: var(--text-muted);
  cursor: pointer;
}

.pass-toggle:hover {
  color: var(--text);
}

.submit-btn {
  width: 100%;
  margin-top: 4px;
}
</style>